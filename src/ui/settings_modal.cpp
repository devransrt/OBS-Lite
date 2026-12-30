#include "ui/settings_modal.h"
#include "platform/hotkeys_tray.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace obslite {

namespace {

bool IsModifierOrMouseVk(uint32_t vk) {
    switch (vk) {
        case VK_LBUTTON:
        case VK_RBUTTON:
        case VK_CANCEL:
        case VK_MBUTTON:
        case VK_XBUTTON1:
        case VK_XBUTTON2:
        case VK_SHIFT:
        case VK_CONTROL:
        case VK_MENU:
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_LMENU:
        case VK_RMENU:
        case VK_LWIN:
        case VK_RWIN:
        case VK_APPS:
            return true;
        default:
            return false;
    }
}

std::string FormatVkName(uint32_t packedHotkey) {
    return VirtualKeyToName(packedHotkey);
}

const char* PresetDisplayName(QualityPreset preset) {
    switch (preset) {
        case QualityPreset::MinecraftPerformance: return "Minecraft Performans (720p60 HW)";
        case QualityPreset::FullHdBalanced:       return "Full HD Dengeli (1080p30 HW)";
        case QualityPreset::FullHd60Fast:         return "Full HD 60 FPS (1080p60 HW)";
        case QualityPreset::HevcCompact:          return "HEVC Kompakt (1080p30 HEVC)";
        case QualityPreset::Qhd1440p60:           return "2K QHD 60 FPS (1440p60 HW)";
        case QualityPreset::Uhd4k30:              return "4K UHD 30 FPS (2160p30 HW)";
        case QualityPreset::Uhd4k60:              return "4K UHD 60 FPS (2160p60 HEVC)";
        case QualityPreset::Custom:
        default:                                  return "Özel";
    }
}

const char* CodecDisplayName(VideoCodec codec) {
    switch (codec) {
        case VideoCodec::H264_QSV:         return "GPU Donanım H.264 (NVENC / AMF / QSV)";
        case VideoCodec::HEVC_QSV:         return "GPU Donanım HEVC / H.265 (4K Önerilen)";
        case VideoCodec::H264_SW_FALLBACK: return "Yazılım H.264 (CPU Yedek)";
        default:                           return "GPU Donanım H.264 (NVENC / AMF / QSV)";
    }
}

const char* SceneDisplayName(int sceneIdx) {
    switch (sceneIdx) {
        case 0: return "Tam Ekran / Oyun";
        case 1: return "Pencere Kaydı";
        case 2: return "Masaüstü";
        default: return "Tam Ekran / Oyun";
    }
}

void BeginSettingsSection(const char* title, const ObsTheme::Fonts& fonts) {
    if (fonts.bold) {
        ImGui::PushFont(fonts.bold);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    if (fonts.bold) {
        ImGui::PopFont();
    }
    ImGui::Separator();
    ImGui::Spacing();
}

inline float CtrlRightPad() {
    return ObsTheme::Sp(14.0f);
}

bool BeginSettingsGrid(const char* tableId, float cellPadY = 5.0f) {
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ObsTheme::Sp(6.0f), ObsTheme::Sp(cellPadY)));
    if (!ImGui::BeginTable(tableId, 2, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::PopStyleVar();
        return false;
    }
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, ObsTheme::Sp(218.0f));
    ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
    return true;
}

void EndSettingsGrid() {
    ImGui::EndTable();
    ImGui::PopStyleVar();
}

void NextGridRow(const char* label) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-CtrlRightPad());
}

std::string FindSelectedAudioName(
    const std::wstring& selectedId,
    const std::vector<AudioDeviceInfo>& devices,
    const char* defaultLabel) {
    if (selectedId.empty()) {
        return defaultLabel;
    }
    for (const auto& d : devices) {
        if (d.id == selectedId) {
            std::string name = ObsTheme::WideToUtf8(d.name);
            if (d.isDefault) {
                name += " (Varsayılan)";
            }
            return name;
        }
    }
    return "Kayıtlı Aygıt (Bağlı Değil)";
}

} // namespace

void SettingsModal::Open(const AppConfig& currentCfg) {
    Open(currentCfg, SettingsCategory::General);
}

void SettingsModal::Open(const AppConfig& currentCfg, SettingsCategory initialCategory) {
    m_draftCfg = currentCfg;
    m_lastPreviewAudioCfg = currentCfg;
    m_category = initialCategory;
    m_isOpen = true;
    m_requestOpenPopup = true;
    m_audioPreviewActive = false;
    m_monitorError.clear();
    m_listeningHotkey = HotkeyTarget::None;
    std::memset(m_prevKeyStates, 0, sizeof(m_prevKeyStates));
}

bool SettingsModal::AudioSettingsDiffer(const AppConfig& a, const AppConfig& b) {
    auto diffF = [](float x, float y) { return std::fabs(x - y) > 1e-4f; };
    return a.desktopDeviceId != b.desktopDeviceId ||
           a.micDeviceId != b.micDeviceId ||
           a.captureDesktopAudio != b.captureDesktopAudio ||
           a.captureMicAudio != b.captureMicAudio ||
           a.desktopMuted != b.desktopMuted ||
           a.micMuted != b.micMuted ||
           diffF(a.desktopVolume, b.desktopVolume) ||
           diffF(a.micVolume, b.micVolume) ||
           diffF(a.micGainBoostDb, b.micGainBoostDb) ||
           a.micNoiseGateEnabled != b.micNoiseGateEnabled ||
           diffF(a.micGateOpenDb, b.micGateOpenDb) ||
           diffF(a.micGateCloseDb, b.micGateCloseDb) ||
           a.desktopDuckingEnabled != b.desktopDuckingEnabled ||
           diffF(a.desktopDuckAmountDb, b.desktopDuckAmountDb) ||
           a.studioVoiceEnabled != b.studioVoiceEnabled ||
           a.micSpectralDenoise != b.micSpectralDenoise ||
           diffF(a.micDenoiseStrength, b.micDenoiseStrength) ||
           a.micHighPass80Hz != b.micHighPass80Hz ||
           a.micStudioEq != b.micStudioEq ||
           a.micCompressor != b.micCompressor;
}

bool SettingsModal::IsOpen() const {
    return m_isOpen;
}

void SettingsModal::UpdateOutputDirectory(const std::wstring& dir) {
    m_draftCfg.outputDirectory = dir;
}

void SettingsModal::PollHotkeyCapture() {
    if (m_listeningHotkey == HotkeyTarget::None) {
        return;
    }

    for (uint32_t vk = 0x08; vk <= 0xFE; ++vk) {
        const bool isDown = (::GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
        const bool wasDown = m_prevKeyStates[vk];
        m_prevKeyStates[vk] = isDown;

        if (!isDown || wasDown || IsModifierOrMouseVk(vk)) {
            continue;
        }

        if (vk == VK_ESCAPE) {
            m_listeningHotkey = HotkeyTarget::None;
            return;
        }

        uint32_t mods = 0;
        if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) mods |= kHotkeyModCtrl;
        if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    mods |= kHotkeyModAlt;
        if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   mods |= kHotkeyModShift;
        const uint32_t packed = MakeHotkey(vk, mods);

        switch (m_listeningHotkey) {
            case HotkeyTarget::RecordToggle:
                m_draftCfg.hotkeyRecordToggle = packed;
                break;
            case HotkeyTarget::PauseToggle:
                m_draftCfg.hotkeyPauseToggle = packed;
                break;
            case HotkeyTarget::MicMute:
                m_draftCfg.hotkeyMicMute = packed;
                break;
            case HotkeyTarget::Speed2x:
                m_draftCfg.hotkeySpeed2x = packed;
                break;
            case HotkeyTarget::Speed4x:
                m_draftCfg.hotkeySpeed4x = packed;
                break;
            case HotkeyTarget::TrimLast:
                m_draftCfg.hotkeyTrimLast = packed;
                break;
            case HotkeyTarget::TrimLast10:
                m_draftCfg.hotkeyTrimLast10 = packed;
                break;
            case HotkeyTarget::Screenshot:
                m_draftCfg.hotkeyScreenshot = packed;
                break;
            case HotkeyTarget::Bookmark:
                m_draftCfg.hotkeyBookmark = packed;
                break;
            case HotkeyTarget::SplitFile:
                m_draftCfg.hotkeySplitFile = packed;
                break;
            case HotkeyTarget::StudioVoice:
                m_draftCfg.hotkeyStudioVoice = packed;
                break;
            case HotkeyTarget::PrivacyBlackout:
                m_draftCfg.hotkeyPrivacyBlackout = packed;
                break;
            case HotkeyTarget::None:
            default:
                break;
        }
        m_listeningHotkey = HotkeyTarget::None;
        return;
    }
}

void SettingsModal::RenderCategoryList(const ObsTheme::Fonts& fonts) {
    using ObsTheme::Sp;
    static constexpr const char* kCategories[] = {
        "Genel",
        "Çıkış",
        "Ses",
        "Video",
        "Sanal Kamera",
        "Kısayollar",
        "Performans"
    };

    const float sidebarW = Sp(184.0f);
    const float itemH = std::max(Sp(32.0f), ImGui::GetFrameHeight() + Sp(8.0f));

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(10.0f), Sp(10.0f)));
    ImGui::BeginChild(
        "##SettingsSidebar",
        ImVec2(sidebarW, 0.0f),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(4.0f), Sp(6.0f)));
    for (int i = 0; i < 7; ++i) {
        const bool selected = (static_cast<int>(m_category) == i);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Header, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ObsTheme::PrimaryDark);
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
            if (fonts.bold) {
                ImGui::PushFont(fonts.bold);
            }
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
        }

        if (ImGui::Selectable(kCategories[i], selected, ImGuiSelectableFlags_None, ImVec2(0.0f, itemH))) {
            m_category = static_cast<SettingsCategory>(i);
            m_listeningHotkey = HotkeyTarget::None;
        }

        if (selected) {
            if (fonts.bold) {
                ImGui::PopFont();
            }
            ImGui::PopStyleColor(4);
        } else {
            ImGui::PopStyleColor(1);
        }
    }
    ImGui::PopStyleVar();

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void SettingsModal::RenderGeneralTab() {
    using ObsTheme::Sp;
    if (BeginSettingsGrid("##GeneralGrid")) {
        NextGridRow("Uygulama Teması");
        {
            const char* themeLabel = (m_draftCfg.theme == AppTheme::Light)
                ? "Açık Tema (Beyaz)"
                : "Koyu Tema (OBS Yami)";
            if (ImGui::BeginCombo("##ThemeCombo", themeLabel)) {
                if (ImGui::Selectable("Koyu Tema (OBS Yami)", m_draftCfg.theme == AppTheme::Dark)) {
                    m_draftCfg.theme = AppTheme::Dark;
                }
                if (ImGui::Selectable("Açık Tema (Beyaz)", m_draftCfg.theme == AppTheme::Light)) {
                    m_draftCfg.theme = AppTheme::Light;
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Kayıt Başlatıldığında");
        ImGui::Checkbox("Sistem tepsisine küçült", &m_draftCfg.minimizeToTrayOnRecord);

        NextGridRow("Canlı Önizleme");
        ImGui::Checkbox("Önizleme penceresini etkinleştir", &m_draftCfg.previewEnabled);

        NextGridRow("Kayıt Sırasında Önizleme");
        ImGui::Checkbox("Kayıt sırasında önizlemeyi otomatik duraklat", &m_draftCfg.autoPausePreviewOnRecord);

        NextGridRow("Fare İmleci");
        ImGui::Checkbox("Fare imlecini yakalamaya dahil et", &m_draftCfg.captureCursor);

        NextGridRow("Oyun İçi Gösterge");
        ImGui::Checkbox("Kayıt göstergesi (Videoda görünmez)", &m_draftCfg.showRecordingOverlay);

        NextGridRow("Gösterge Konumu");
        ImGui::BeginDisabled(!m_draftCfg.showRecordingOverlay);
        {
            static constexpr const char* kCorners[] = { "Sol Üst", "Sağ Üst", "Sol Alt", "Sağ Alt" };
            const int cIdx = std::clamp(m_draftCfg.overlayCorner, 0, 3);
            if (ImGui::BeginCombo("##OsdCorner", kCorners[cIdx])) {
                for (int i = 0; i < 4; ++i) {
                    if (ImGui::Selectable(kCorners[i], m_draftCfg.overlayCorner == i)) {
                        m_draftCfg.overlayCorner = i;
                    }
                }
                ImGui::EndCombo();
            }
        }
        ImGui::EndDisabled();

        NextGridRow("Kısayol Sesleri");
        ImGui::Checkbox("Kayıt/Duraklat/Sustur sesli bildirim (F8/F9/F10)", &m_draftCfg.playHotkeySounds);

        EndSettingsGrid();
    }

    ImGui::Spacing();
    ImGui::Spacing();

    const float summaryH = ImGui::GetTextLineHeightWithSpacing() * 3.0f + Sp(24.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(10.0f)));
    ImGui::BeginChild(
        "##GeneralSummaryBox",
        ImVec2(0.0f, summaryH),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    ImGui::Text("Donanım Profili: GPU Donanım Kodlayıcı (NVENC / AMF / Intel QSV)");
    ImGui::Text("Etkin Sahne: %s", SceneDisplayName(m_draftCfg.activeSceneIndex));
    ImGui::Text("Etkin Kalite Profili: %s", PresetDisplayName(m_draftCfg.activePreset));
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void SettingsModal::RenderOutputTab(SettingsModalActions& actions) {
    using ObsTheme::Sp;
    if (BeginSettingsGrid("##OutputGrid")) {
        NextGridRow("Kayıt Klasörü");
        {
            const float browseW = std::max(Sp(92.0f), ImGui::CalcTextSize("Gözat...").x + Sp(22.0f));
            const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            const float availRight = (std::max)(Sp(120.0f), ImGui::GetContentRegionAvail().x - CtrlRightPad());
            const float pathW = std::max(Sp(100.0f), availRight - browseW - spacing);
            std::string dirUtf8 = m_draftCfg.outputDirectory.empty()
                ? std::string("Varsayılan (%USERPROFILE%\\Videos\\Kayitlar)")
                : ObsTheme::WideToUtf8(m_draftCfg.outputDirectory);
            char pathBuf[1024]{};
            std::snprintf(pathBuf, sizeof(pathBuf), "%s", dirUtf8.c_str());

            ImGui::SetNextItemWidth(pathW);
            ImGui::InputText("##OutputDir", pathBuf, sizeof(pathBuf), ImGuiInputTextFlags_ReadOnly);
            ImGui::SameLine(0.0f, spacing);
            if (ImGui::Button("Gözat...", ImVec2(browseW, 0.0f))) {
                actions.browseOutputDir = true;
            }
        }

        NextGridRow("Kalite Profili");
        if (ImGui::BeginCombo("##PresetCombo", PresetDisplayName(m_draftCfg.activePreset))) {
            static constexpr QualityPreset kPresets[] = {
                QualityPreset::MinecraftPerformance,
                QualityPreset::FullHdBalanced,
                QualityPreset::FullHd60Fast,
                QualityPreset::HevcCompact,
                QualityPreset::Qhd1440p60,
                QualityPreset::Uhd4k30,
                QualityPreset::Uhd4k60,
                QualityPreset::Custom
            };
            for (QualityPreset p : kPresets) {
                const bool sel = (m_draftCfg.activePreset == p);
                if (ImGui::Selectable(PresetDisplayName(p), sel)) {
                    if (p != QualityPreset::Custom) {
                        ApplyQualityPreset(m_draftCfg, p);
                    } else {
                        m_draftCfg.activePreset = QualityPreset::Custom;
                    }
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        NextGridRow("Video Kodlayıcı");
        if (ImGui::BeginCombo("##CodecCombo", CodecDisplayName(m_draftCfg.codec))) {
            static constexpr VideoCodec kCodecs[] = {
                VideoCodec::H264_QSV,
                VideoCodec::HEVC_QSV,
                VideoCodec::H264_SW_FALLBACK
            };
            for (VideoCodec c : kCodecs) {
                const bool sel = (m_draftCfg.codec == c);
                if (ImGui::Selectable(CodecDisplayName(c), sel)) {
                    m_draftCfg.codec = c;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        NextGridRow("Video Bit Hızı");
        {
            int bitrate = static_cast<int>(m_draftCfg.videoBitrateKbps);
            if (ImGui::SliderInt("##VideoBitrate", &bitrate, 1500, 60000, "%d kbps", ImGuiSliderFlags_AlwaysClamp)) {
                m_draftCfg.videoBitrateKbps = static_cast<uint32_t>(bitrate);
                m_draftCfg.activePreset = QualityPreset::Custom;
            }
        }

        NextGridRow("Anahtar Kare Aralığı");
        {
            int keySec = static_cast<int>(m_draftCfg.keyframeIntervalSec);
            if (ImGui::SliderInt("##KeyframeInt", &keySec, 1, 10, "%d sn", ImGuiSliderFlags_AlwaysClamp)) {
                m_draftCfg.keyframeIntervalSec = static_cast<uint32_t>(keySec);
            }
        }

        NextGridRow("Ses Bit Hızı");
        {
            char audioPreview[32]{};
            std::snprintf(audioPreview, sizeof(audioPreview), "%u kbps", m_draftCfg.audioBitrateKbps);
            if (ImGui::BeginCombo("##AudioBitrate", audioPreview)) {
                static constexpr uint32_t kRates[] = { 128, 160, 192, 256, 320 };
                for (uint32_t r : kRates) {
                    char itemBuf[32]{};
                    std::snprintf(itemBuf, sizeof(itemBuf), "%u kbps", r);
                    const bool sel = (m_draftCfg.audioBitrateKbps == r);
                    if (ImGui::Selectable(itemBuf, sel)) {
                        m_draftCfg.audioBitrateKbps = r;
                        m_draftCfg.activePreset = QualityPreset::Custom;
                    }
                    if (sel) {
                        ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Ses İzleri (MP4)");
        ImGui::Checkbox("Çoklu ses izi kaydet (İz 1: Masaüstü, İz 2: Mikrofon)", &m_draftCfg.multiTrackAudio);

        EndSettingsGrid();
    }
}

void SettingsModal::RenderAudioTab(
    const UiDevicesState& devices,
    const TelemetrySnapshot& telemetry,
    const MeterSnapshot& micMeter,
    const ObsTheme::Fonts& fonts,
    SettingsModalActions& actions) {
    using ObsTheme::Sp;

    const bool isRecording =
        (telemetry.state == RecordState::Recording || telemetry.state == RecordState::Paused);
    const bool monitorActive = telemetry.micMonitorActive && !isRecording;
    const bool micMutedOrOff = (!m_draftCfg.captureMicAudio || m_draftCfg.micMuted);

    // -------------------------------------------------------------------------
    // Live Self-Monitoring Card: "Canlı Ses Testi (Kendimi Duy)"
    // -------------------------------------------------------------------------
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::PushStyleColor(ImGuiCol_Border, monitorActive ? ObsTheme::Primary : ObsTheme::Border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(11.0f)));
    ImGui::BeginChild(
        "##MicMonitorCard",
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar();

    // Header Row: Title + live status badge
    {
        if (fonts.bold) {
            ImGui::PushFont(fonts.bold);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::Text);
        ImGui::TextUnformatted("Canlı Ses Testi (Kendimi Duy)");
        ImGui::PopStyleColor();
        if (fonts.bold) {
            ImGui::PopFont();
        }

        const char* statusText = monitorActive
            ? "CANLI DİNLEME AÇIK"
            : (isRecording ? "KAYITTA KAPALI" : "HAZIR");
        const ImVec4 statusCol = monitorActive
            ? ObsTheme::GreenLit
            : (isRecording ? ObsTheme::YellowLit : ObsTheme::TextMuted);
        const ImU32 dotCol = monitorActive
            ? ObsTheme::GreenLitU32
            : (isRecording ? ObsTheme::YellowLitU32 : ObsTheme::Grey1U32);

        ImFont* badgeFont = fonts.small ? fonts.small : ImGui::GetFont();
        const float badgeFontSize = badgeFont ? badgeFont->FontSize : ImGui::GetFontSize();
        const ImVec2 badgeTextSz = badgeFont
            ? badgeFont->CalcTextSizeA(badgeFontSize, FLT_MAX, 0.0f, statusText)
            : ImGui::CalcTextSize(statusText);
        const float dotR = Sp(4.0f);
        const float badgeTotalW = dotR * 2.0f + Sp(6.0f) + badgeTextSz.x;

        ImGui::SameLine();
        const float availW = ImGui::GetContentRegionAvail().x;
        if (availW > badgeTotalW + Sp(8.0f)) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + availW - badgeTotalW);
        }
        const ImVec2 badgePos = ImGui::GetCursorScreenPos();
        const float lineH = ImGui::GetTextLineHeight();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddCircleFilled(
            ImVec2(badgePos.x + dotR, badgePos.y + lineH * 0.5f),
            dotR,
            dotCol);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + dotR * 2.0f + Sp(6.0f));
        if (fonts.small) {
            ImGui::PushFont(fonts.small);
        }
        ImGui::PushStyleColor(ImGuiCol_Text, statusCol);
        ImGui::TextUnformatted(statusText);
        ImGui::PopStyleColor();
        if (fonts.small) {
            ImGui::PopFont();
        }
    }

    ImGui::Separator();
    ImGui::Spacing();

    // Action Row: Prominent Monitor Toggle + Refresh Audio Devices button
    {
        const float btnH = std::max(Sp(30.0f), ImGui::GetFrameHeight() + Sp(4.0f));
        const char* toggleLabel = monitorActive
            ? "Ses Testini Durdur"
            : "Ses Testini Başlat (Kendimi Duy)";
        const float toggleMinW = std::max(Sp(236.0f), ImGui::CalcTextSize(toggleLabel).x + Sp(28.0f));

        ImGui::BeginDisabled(isRecording);
        if (monitorActive) {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
            if (fonts.bold) {
                ImGui::PushFont(fonts.bold);
            }
            if (ImGui::Button(toggleLabel, ImVec2(toggleMinW, btnH))) {
                actions.stopMicMonitor = true;
                m_monitorError.clear();
            }
            if (fonts.bold) {
                ImGui::PopFont();
            }
            ImGui::PopStyleColor(4);
        } else {
            if (fonts.bold) {
                ImGui::PushFont(fonts.bold);
            }
            if (ImGui::Button(toggleLabel, ImVec2(toggleMinW, btnH))) {
                actions.previewAudioDraft = true;
                actions.toggleMicMonitor = true;
                m_audioPreviewActive = true;
                m_lastPreviewAudioCfg = m_draftCfg;
                m_monitorError.clear();
            }
            if (fonts.bold) {
                ImGui::PopFont();
            }
        }
        ImGui::EndDisabled();

        const float refreshW = std::max(Sp(146.0f), ImGui::CalcTextSize("Ses Aygıtlarını Yenile").x + Sp(22.0f));
        ImGui::SameLine();
        const float remW = ImGui::GetContentRegionAvail().x;
        if (remW > refreshW + Sp(6.0f)) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + remW - refreshW);
        }
        if (ImGui::Button("Ses Aygıtlarını Yenile", ImVec2(refreshW, btnH))) {
            actions.refreshDevices = true;
        }
    }

    if (isRecording) {
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::YellowLit);
        ImGui::TextWrapped("Kayıt sırasında yankıyı önlemek için ses testi otomatik olarak kapalıdır.");
        ImGui::PopStyleColor();
    } else if (micMutedOrOff) {
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::YellowLit);
        ImGui::TextWrapped(
            !m_draftCfg.captureMicAudio
                ? "Uyarı: Mikrofon yakalama kapalı. Aşağıdan 'Mikrofon sesini yakala' seçeneğini açın."
                : "Uyarı: Mikrofon susturulmuş. Sesinizi duymak için 'Sustur' işaretini kaldırın.");
        ImGui::PopStyleColor();
    }

    if (!m_monitorError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::RedLit);
        ImGui::TextWrapped("Ses çıkışı açılamadı: %s", m_monitorError.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();

    // Live Horizontal Mic Level Bar (OBS Yami dB scale)
    {
        constexpr float kMinDb = -60.0f;
        constexpr float kMaxDb = 0.0f;
        constexpr float kYellowDb = -20.0f;
        constexpr float kRedDb = -9.0f;
        auto dbToNorm = [](float db) -> float {
            if (!std::isfinite(db)) return 0.0f;
            return std::clamp((db - kMinDb) / (kMaxDb - kMinDb), 0.0f, 1.0f);
        };

        const float peakDb = std::clamp(std::max(micMeter.peakL, micMeter.peakR), kMinDb, kMaxDb);
        const float rmsDb = std::clamp(std::max(micMeter.rmsL, micMeter.rmsR), kMinDb, kMaxDb);

        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
        ImGui::TextUnformatted("Mikrofon Seviyesi");
        ImGui::PopStyleColor();

        char dbBuf[32]{};
        if (micMutedOrOff || peakDb <= (kMinDb + 0.5f)) {
            std::snprintf(dbBuf, sizeof(dbBuf), "-inf dB");
        } else {
            std::snprintf(dbBuf, sizeof(dbBuf), "%.1f dB", peakDb);
        }

        const ImVec2 dbSz = ImGui::CalcTextSize(dbBuf);
        ImGui::SameLine();
        const float rightAvail = ImGui::GetContentRegionAvail().x;
        if (rightAvail > dbSz.x) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + rightAvail - dbSz.x);
        }
        ImGui::PushStyleColor(
            ImGuiCol_Text,
            micMutedOrOff ? ObsTheme::TextMuted : ((peakDb > -3.0f) ? ObsTheme::RedLit : ObsTheme::TextLight));
        ImGui::TextUnformatted(dbBuf);
        ImGui::PopStyleColor();

        const float barW = std::max(Sp(140.0f), ImGui::GetContentRegionAvail().x);
        const float barH = Sp(10.0f);
        const float tickLen = Sp(3.0f);
        ImFont* scaleFont = fonts.small ? fonts.small : ImGui::GetFont();
        const float scaleFontSize = scaleFont ? std::max(Sp(10.0f), scaleFont->FontSize * 0.85f) : Sp(10.5f);
        const float totalMeterH = barH + Sp(2.0f) + tickLen + scaleFontSize + Sp(2.0f);

        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const ImVec2 pMax(pMin.x + barW, pMin.y + barH);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(
            ImVec2(pMin.x - 1.0f, pMin.y - 1.0f),
            ImVec2(pMax.x + 1.0f, pMax.y + 1.0f),
            ObsTheme::BgPreviewU32,
            2.0f);

        const float yellowFrac = dbToNorm(kYellowDb);
        const float redFrac = dbToNorm(kRedDb);
        const float xGreenEnd = pMin.x + barW * yellowFrac;
        const float xYellowEnd = pMin.x + barW * redFrac;

        dl->AddRectFilled(pMin, ImVec2(xGreenEnd, pMax.y), ObsTheme::GreenUnlitU32);
        dl->AddRectFilled(ImVec2(xGreenEnd, pMin.y), ImVec2(xYellowEnd, pMax.y), ObsTheme::YellowUnlitU32);
        dl->AddRectFilled(ImVec2(xYellowEnd, pMin.y), pMax, ObsTheme::RedUnlitU32);

        if (!micMutedOrOff) {
            const float rmsNorm = dbToNorm(rmsDb);
            if (rmsNorm > 0.001f) {
                const float litGreenEnd = pMin.x + barW * std::min(rmsNorm, yellowFrac);
                if (litGreenEnd > pMin.x) {
                    dl->AddRectFilled(pMin, ImVec2(litGreenEnd, pMax.y), ObsTheme::GreenLitU32);
                }
                if (rmsNorm > yellowFrac) {
                    const float litYellowEnd = pMin.x + barW * std::min(rmsNorm, redFrac);
                    if (litYellowEnd > xGreenEnd) {
                        dl->AddRectFilled(ImVec2(xGreenEnd, pMin.y), ImVec2(litYellowEnd, pMax.y), ObsTheme::YellowLitU32);
                    }
                }
                if (rmsNorm > redFrac) {
                    const float litRedEnd = pMin.x + barW * std::min(rmsNorm, 1.0f);
                    if (litRedEnd > xYellowEnd) {
                        dl->AddRectFilled(ImVec2(xYellowEnd, pMin.y), ImVec2(litRedEnd, pMax.y), ObsTheme::RedLitU32);
                    }
                }
            }
            if (peakDb > (kMinDb + 0.5f)) {
                const float peakNorm = dbToNorm(peakDb);
                const float markerX = std::clamp(pMin.x + barW * peakNorm - 1.0f, pMin.x, pMax.x - 2.0f);
                dl->AddRectFilled(ImVec2(markerX, pMin.y), ImVec2(markerX + 2.0f, pMax.y), ObsTheme::TextU32);
            }
        }

        // Visual Noise Gate open-threshold marker when Noise Gate is enabled
        if (m_draftCfg.micNoiseGateEnabled) {
            const float gateNorm = dbToNorm(m_draftCfg.micGateOpenDb);
            const float gx = std::clamp(pMin.x + barW * gateNorm, pMin.x + 1.0f, pMax.x - 1.0f);
            dl->AddLine(ImVec2(gx, pMin.y - 1.0f), ImVec2(gx, pMax.y + 1.0f), ObsTheme::YellowLitU32, 2.0f);
        }

        static constexpr int kTicks[] = { -60, -50, -40, -30, -20, -10, 0 };
        const float tickTopY = pMax.y + Sp(2.0f);
        const float tickBotY = tickTopY + tickLen;
        const float labelY = tickBotY + 1.0f;
        for (int dbTick : kTicks) {
            const float tx = std::floor(pMin.x + barW * dbToNorm(static_cast<float>(dbTick)) + 0.5f);
            dl->AddLine(ImVec2(tx, tickTopY), ImVec2(tx, tickBotY), ObsTheme::Grey1U32, 1.0f);
            char tickBuf[16]{};
            std::snprintf(tickBuf, sizeof(tickBuf), "%d", dbTick);
            const ImVec2 ts = scaleFont
                ? scaleFont->CalcTextSizeA(scaleFontSize, FLT_MAX, 0.0f, tickBuf)
                : ImGui::CalcTextSize(tickBuf);
            float lx = tx - ts.x * 0.5f;
            if (dbTick == -60) lx = pMin.x;
            else if (dbTick == 0) lx = pMin.x + barW - ts.x;
            lx = std::clamp(lx, pMin.x, pMin.x + barW - ts.x);
            dl->AddText(scaleFont, scaleFontSize, ImVec2(lx, labelY), ObsTheme::TextMutedU32, tickBuf);
        }

        ImGui::Dummy(ImVec2(barW, totalMeterH));
    }

    // Live DSP Status Indicators Row
    {
        if (fonts.small) {
            ImGui::PushFont(fonts.small);
        }

        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::TextUnformatted("Stüdyo Ses:");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, Sp(4.0f));
        if (m_draftCfg.studioVoiceEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::GreenLit);
            if (m_draftCfg.micSpectralDenoise && telemetry.studioDenoiseGainDb < -0.5f) {
                ImGui::Text("AÇIK (%.1f dB)", telemetry.studioDenoiseGainDb);
            } else {
                ImGui::TextUnformatted("AÇIK");
            }
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
            ImGui::TextUnformatted("KAPALI");
            ImGui::PopStyleColor();
        }

        ImGui::SameLine(0.0f, Sp(10.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::Border);
        ImGui::TextUnformatted("|");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, Sp(10.0f));

        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::TextUnformatted("Noise Gate:");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, Sp(4.0f));
        if (!m_draftCfg.micNoiseGateEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
            ImGui::TextUnformatted("KAPALI");
            ImGui::PopStyleColor();
        } else if (telemetry.micGateOpen) {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::GreenLit);
            ImGui::TextUnformatted("AÇIK");
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::YellowLit);
            ImGui::TextUnformatted("KAPALI (Sessiz)");
            ImGui::PopStyleColor();
        }

        ImGui::SameLine(0.0f, Sp(10.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::Border);
        ImGui::TextUnformatted("|");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, Sp(10.0f));

        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::Text("Kazanç: +%.1f dB", m_draftCfg.micGainBoostDb);
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::TextWrapped(
            "Ayarları değiştirirken kendi sesinizi anlık duyarsınız. Pencere kapanınca veya kayıt başlayınca otomatik durur. "
            "Kulaklıkla test önerilir; hoparlörde yankı olabilir.");
        ImGui::PopStyleColor();

        if (fonts.small) {
            ImGui::PopFont();
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::Spacing();

    if (BeginSettingsGrid("##AudioGrid", 3.5f)) {
        NextGridRow("Masaüstü Sesi");
        ImGui::Checkbox("Masaüstü sesini yakala (WASAPI Loopback)", &m_draftCfg.captureDesktopAudio);

        NextGridRow("Masaüstü Ses Aygıtı");
        ImGui::BeginDisabled(!m_draftCfg.captureDesktopAudio);
        {
            const std::string preview = FindSelectedAudioName(
                m_draftCfg.desktopDeviceId,
                devices.playbackDevices,
                "Varsayılan Windows Çıkışı");
            if (ImGui::BeginCombo("##DesktopDev", preview.c_str())) {
                const bool defSel = m_draftCfg.desktopDeviceId.empty();
                if (ImGui::Selectable("Varsayılan Windows Çıkışı", defSel)) {
                    m_draftCfg.desktopDeviceId.clear();
                }
                if (defSel) ImGui::SetItemDefaultFocus();

                for (size_t i = 0; i < devices.playbackDevices.size(); ++i) {
                    const auto& d = devices.playbackDevices[i];
                    std::string itemLabel = ObsTheme::WideToUtf8(d.name);
                    if (d.isDefault) itemLabel += " (Varsayılan)";
                    itemLabel += "##pb_" + std::to_string(i);

                    const bool sel = (!m_draftCfg.desktopDeviceId.empty() && m_draftCfg.desktopDeviceId == d.id);
                    if (ImGui::Selectable(itemLabel.c_str(), sel)) {
                        m_draftCfg.desktopDeviceId = d.id;
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Masaüstü Ses Düzeyi");
        {
            using ObsTheme::Sp;
            const ImGuiStyle& st = ImGui::GetStyle();
            const float muteW = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize("Sustur").x;
            const float spacing = st.ItemSpacing.x;
            const float availRight = (std::max)(Sp(120.0f), ImGui::GetContentRegionAvail().x - CtrlRightPad());
            const float sliderW = std::max(Sp(80.0f), availRight - muteW - spacing);
            float pct = m_draftCfg.desktopVolume * 100.0f;
            ImGui::SetNextItemWidth(sliderW);
            if (ImGui::SliderFloat("##DesktopVol", &pct, 0.0f, 150.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
                m_draftCfg.desktopVolume = std::clamp(pct / 100.0f, 0.0f, 1.5f);
            }
            ImGui::SameLine(0.0f, spacing);
            ImGui::Checkbox("Sustur##DeskMute", &m_draftCfg.desktopMuted);
        }
        ImGui::EndDisabled();

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Dummy(ImVec2(0.0f, ObsTheme::Sp(6.0f)));
        ImGui::TableSetColumnIndex(1);
        ImGui::Separator();

        NextGridRow("Mikrofon / Aux");
        ImGui::Checkbox("Mikrofon sesini yakala (WASAPI Capture)", &m_draftCfg.captureMicAudio);

        NextGridRow("Mikrofon Aygıtı");
        ImGui::BeginDisabled(!m_draftCfg.captureMicAudio);
        {
            const std::string preview = FindSelectedAudioName(
                m_draftCfg.micDeviceId,
                devices.captureDevices,
                "Varsayılan Windows Mikrofonu");
            if (ImGui::BeginCombo("##MicDev", preview.c_str())) {
                const bool defSel = m_draftCfg.micDeviceId.empty();
                if (ImGui::Selectable("Varsayılan Windows Mikrofonu", defSel)) {
                    m_draftCfg.micDeviceId.clear();
                }
                if (defSel) ImGui::SetItemDefaultFocus();

                for (size_t i = 0; i < devices.captureDevices.size(); ++i) {
                    const auto& d = devices.captureDevices[i];
                    std::string itemLabel = ObsTheme::WideToUtf8(d.name);
                    if (d.isDefault) itemLabel += " (Varsayılan)";
                    itemLabel += "##cap_" + std::to_string(i);

                    const bool sel = (!m_draftCfg.micDeviceId.empty() && m_draftCfg.micDeviceId == d.id);
                    if (ImGui::Selectable(itemLabel.c_str(), sel)) {
                        m_draftCfg.micDeviceId = d.id;
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Mikrofon Ses Düzeyi");
        {
            using ObsTheme::Sp;
            const ImGuiStyle& st = ImGui::GetStyle();
            const float muteW = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize("Sustur").x;
            const float spacing = st.ItemSpacing.x;
            const float availRight = (std::max)(Sp(120.0f), ImGui::GetContentRegionAvail().x - CtrlRightPad());
            const float sliderW = std::max(Sp(80.0f), availRight - muteW - spacing);
            float pct = m_draftCfg.micVolume * 100.0f;
            ImGui::SetNextItemWidth(sliderW);
            if (ImGui::SliderFloat("##MicVol", &pct, 0.0f, 150.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
                m_draftCfg.micVolume = std::clamp(pct / 100.0f, 0.0f, 1.5f);
            }
            ImGui::SameLine(0.0f, spacing);
            ImGui::Checkbox("Sustur##MicMute", &m_draftCfg.micMuted);
        }

        NextGridRow("Mikrofon Kazancı (Boost)");
        {
            if (ImGui::SliderFloat("##MicBoostDb", &m_draftCfg.micGainBoostDb, 0.0f, 24.0f, "+%.1f dB", ImGuiSliderFlags_AlwaysClamp)) {
                m_draftCfg.micGainBoostDb = std::clamp(m_draftCfg.micGainBoostDb, 0.0f, 24.0f);
            }
        }
        ImGui::EndDisabled();

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Dummy(ImVec2(0.0f, ObsTheme::Sp(6.0f)));
        ImGui::TableSetColumnIndex(1);
        ImGui::Separator();

        NextGridRow("Stüdyo Ses Modu (DSP)");
        ImGui::Checkbox("Stüdyo Ses Modunu Etkinleştir (Broadcast Kalitesi)", &m_draftCfg.studioVoiceEnabled);

        ImGui::BeginDisabled(!m_draftCfg.studioVoiceEnabled);
        {
            NextGridRow("Spektral Gürültü Engelleme");
            ImGui::Checkbox("Arka plan gürültüsünü temizle (Kısık Ses Korumalı)", &m_draftCfg.micSpectralDenoise);

            NextGridRow("Gürültü Engelleme Şiddeti");
            ImGui::BeginDisabled(!m_draftCfg.micSpectralDenoise);
            {
                float pct = m_draftCfg.micDenoiseStrength * 100.0f;
                if (ImGui::SliderFloat("##DenoiseStrength", &pct, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
                    m_draftCfg.micDenoiseStrength = std::clamp(pct / 100.0f, 0.0f, 1.0f);
                }
            }
            ImGui::EndDisabled();

            NextGridRow("80 Hz Dip Filtre");
            ImGui::Checkbox("Dip uğultuyu kes (High-Pass 80 Hz)", &m_draftCfg.micHighPass80Hz);

            NextGridRow("Yayın Stüdyo EQ");
            ImGui::Checkbox("Ses sıcaklığı, netlik ve De-Ess EQ", &m_draftCfg.micStudioEq);

            NextGridRow("Vokal Kompresör");
            ImGui::Checkbox("Kısık ve yüksek sesleri dengele (+7.5 dB Broadcast)", &m_draftCfg.micCompressor);
        }
        ImGui::EndDisabled();

        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Dummy(ImVec2(0.0f, ObsTheme::Sp(6.0f)));
        ImGui::TableSetColumnIndex(1);
        ImGui::Separator();

        NextGridRow("Gürültü Kapısı (DSP)");
        ImGui::Checkbox("Gürültü kapısını etkinleştir (Kısık ses için kapalı önerilir)", &m_draftCfg.micNoiseGateEnabled);

        NextGridRow("Açılma / Kapanma Eşiği");
        ImGui::BeginDisabled(!m_draftCfg.micNoiseGateEnabled);
        {
            using ObsTheme::Sp;
            const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
            const float availRight = (std::max)(Sp(120.0f), ImGui::GetContentRegionAvail().x - CtrlRightPad());
            const float halfW = std::max(Sp(60.0f), (availRight - gap) * 0.5f);
            ImGui::SetNextItemWidth(halfW);
            if (ImGui::SliderFloat("##GateOpen", &m_draftCfg.micGateOpenDb, -64.0f, -12.0f, "Aç: %.0f dB", ImGuiSliderFlags_AlwaysClamp)) {
                if (m_draftCfg.micGateCloseDb > m_draftCfg.micGateOpenDb - 2.0f) {
                    m_draftCfg.micGateCloseDb = std::max(-64.0f, m_draftCfg.micGateOpenDb - 4.0f);
                }
            }
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(halfW);
            if (ImGui::SliderFloat("##GateClose", &m_draftCfg.micGateCloseDb, -64.0f, -14.0f, "Kapan: %.0f dB", ImGuiSliderFlags_AlwaysClamp)) {
                if (m_draftCfg.micGateCloseDb > m_draftCfg.micGateOpenDb - 2.0f) {
                    m_draftCfg.micGateCloseDb = std::max(-64.0f, m_draftCfg.micGateOpenDb - 2.0f);
                }
            }
        }
        ImGui::EndDisabled();

        NextGridRow("Ses Kısma (Ducking)");
        ImGui::Checkbox("Konuşurken oyun/masaüstü sesini otomatik kıs", &m_draftCfg.desktopDuckingEnabled);

        NextGridRow("Kısma Miktarı");
        ImGui::BeginDisabled(!m_draftCfg.desktopDuckingEnabled);
        if (ImGui::SliderFloat("##DuckAmount", &m_draftCfg.desktopDuckAmountDb, -20.0f, -2.0f, "%.0f dB", ImGuiSliderFlags_AlwaysClamp)) {
            m_draftCfg.desktopDuckAmountDb = std::clamp(m_draftCfg.desktopDuckAmountDb, -24.0f, -2.0f);
        }
        ImGui::EndDisabled();

        EndSettingsGrid();
    }

    // Apply live draft DSP / volume / device edits immediately while testing so the user hears changes in real time.
    if ((telemetry.micMonitorActive || m_audioPreviewActive) && AudioSettingsDiffer(m_draftCfg, m_lastPreviewAudioCfg)) {
        actions.previewAudioDraft = true;
        m_audioPreviewActive = true;
        m_lastPreviewAudioCfg = m_draftCfg;
    }
}

void SettingsModal::RenderVideoTab(const UiDevicesState& devices, SettingsModalActions& actions) {
    if (ImGui::Button("Ekran ve Pencereleri Yenile")) {
        actions.refreshDevices = true;
    }
    ImGui::Spacing();

    if (BeginSettingsGrid("##VideoGrid")) {
        NextGridRow("Yakalama Modu");
        {
            const char* modeLabel = (m_draftCfg.captureMode == CaptureMode::DisplayDXGI)
                ? "Ekran Yakalama (DXGI DDA)"
                : "Pencere Yakalama (Windows Graphics Capture)";
            if (ImGui::BeginCombo("##CapMode", modeLabel)) {
                if (ImGui::Selectable("Ekran Yakalama (DXGI DDA)", m_draftCfg.captureMode == CaptureMode::DisplayDXGI)) {
                    m_draftCfg.captureMode = CaptureMode::DisplayDXGI;
                    if (m_draftCfg.activeSceneIndex == 1) {
                        m_draftCfg.activeSceneIndex = 0;
                    }
                }
                if (ImGui::Selectable("Pencere Yakalama (Windows Graphics Capture)", m_draftCfg.captureMode == CaptureMode::WindowWGC)) {
                    m_draftCfg.captureMode = CaptureMode::WindowWGC;
                    m_draftCfg.activeSceneIndex = 1;
                }
                ImGui::EndCombo();
            }
        }

        if (m_draftCfg.captureMode == CaptureMode::DisplayDXGI) {
            NextGridRow("Hedef Ekran");
            char previewBuf[256] = "Ekran 1 (Birincil)";
            for (const auto& m : devices.monitors) {
                if (m.index == m_draftCfg.monitorIndex) {
                    const std::string nameUtf8 = ObsTheme::WideToUtf8(m.name);
                    std::snprintf(
                        previewBuf,
                        sizeof(previewBuf),
                        "Ekran %d: %s (%dx%d @ %dHz)%s",
                        m.index + 1,
                        nameUtf8.empty() ? "Monitör" : nameUtf8.c_str(),
                        m.width,
                        m.height,
                        m.refreshHz,
                        m.isPrimary ? " [Birincil]" : "");
                    break;
                }
            }
            if (ImGui::BeginCombo("##MonitorCombo", previewBuf)) {
                if (devices.monitors.empty()) {
                    ImGui::Selectable("Ekran 1 (Varsayılan)", true);
                } else {
                    for (const auto& m : devices.monitors) {
                        const std::string nameUtf8 = ObsTheme::WideToUtf8(m.name);
                        char itemBuf[256]{};
                        std::snprintf(
                            itemBuf,
                            sizeof(itemBuf),
                            "Ekran %d: %s (%dx%d @ %dHz)%s##mon_%d",
                            m.index + 1,
                            nameUtf8.empty() ? "Monitör" : nameUtf8.c_str(),
                            m.width,
                            m.height,
                            m.refreshHz,
                            m.isPrimary ? " [Birincil]" : "",
                            m.index);
                        const bool sel = (m.index == m_draftCfg.monitorIndex);
                        if (ImGui::Selectable(itemBuf, sel)) {
                            m_draftCfg.monitorIndex = m.index;
                        }
                        if (sel) ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        } else {
            NextGridRow("Hedef Pencere");
            std::string previewStr = m_draftCfg.targetWindowTitle.empty()
                ? std::string("Pencere seçin...")
                : ObsTheme::WideToUtf8(m_draftCfg.targetWindowTitle);
            for (const auto& w : devices.windows) {
                if (w.hwnd != 0 && w.hwnd == m_draftCfg.targetHwnd) {
                    const std::string proc = ObsTheme::WideToUtf8(w.processName);
                    const std::string title = ObsTheme::WideToUtf8(w.title);
                    previewStr = "[" + proc + "] " + title;
                    break;
                }
            }
            if (ImGui::BeginCombo("##WindowCombo", previewStr.c_str())) {
                if (devices.windows.empty()) {
                    ImGui::TextDisabled("Açık pencere bulunamadı - Yenile'ye tıklayın.");
                } else {
                    for (size_t i = 0; i < devices.windows.size(); ++i) {
                        const auto& w = devices.windows[i];
                        const std::string proc = ObsTheme::WideToUtf8(w.processName);
                        const std::string title = ObsTheme::WideToUtf8(w.title);
                        char itemBuf[512]{};
                        std::snprintf(
                            itemBuf,
                            sizeof(itemBuf),
                            "[%s] %s (%dx%d)##win_%zu",
                            proc.c_str(),
                            title.c_str(),
                            w.width,
                            w.height,
                            i);
                        const bool sel = (w.hwnd == m_draftCfg.targetHwnd && w.hwnd != 0);
                        if (ImGui::Selectable(itemBuf, sel)) {
                            m_draftCfg.targetHwnd = w.hwnd;
                            m_draftCfg.targetWindowTitle = w.title;
                        }
                        if (sel) ImGui::SetItemDefaultFocus();
                    }
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Çıkış Çözünürlüğü");
        {
            const bool is720  = (m_draftCfg.outputWidth == 1280 && m_draftCfg.outputHeight == 720);
            const bool is900  = (m_draftCfg.outputWidth == 1600 && m_draftCfg.outputHeight == 900);
            const bool is1080 = (m_draftCfg.outputWidth == 1920 && m_draftCfg.outputHeight == 1080);
            const bool is1440 = (m_draftCfg.outputWidth == 2560 && m_draftCfg.outputHeight == 1440);
            const bool is4k   = (m_draftCfg.outputWidth == 3840 && m_draftCfg.outputHeight == 2160);

            char resPreview[64]{};
            if (is720) std::snprintf(resPreview, sizeof(resPreview), "1280x720 (HD 720p)");
            else if (is900) std::snprintf(resPreview, sizeof(resPreview), "1600x900 (HD+)");
            else if (is1080) std::snprintf(resPreview, sizeof(resPreview), "1920x1080 (Full HD)");
            else if (is1440) std::snprintf(resPreview, sizeof(resPreview), "2560x1440 (2K QHD)");
            else if (is4k) std::snprintf(resPreview, sizeof(resPreview), "3840x2160 (4K UHD)");
            else std::snprintf(resPreview, sizeof(resPreview), "Özel (%ux%u)", m_draftCfg.outputWidth, m_draftCfg.outputHeight);

            if (ImGui::BeginCombo("##ResCombo", resPreview)) {
                if (ImGui::Selectable("1280x720 (HD 720p)", is720)) {
                    m_draftCfg.outputWidth = 1280;
                    m_draftCfg.outputHeight = 720;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("1600x900 (HD+)", is900)) {
                    m_draftCfg.outputWidth = 1600;
                    m_draftCfg.outputHeight = 900;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("1920x1080 (Full HD)", is1080)) {
                    m_draftCfg.outputWidth = 1920;
                    m_draftCfg.outputHeight = 1080;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("2560x1440 (2K QHD)", is1440)) {
                    m_draftCfg.outputWidth = 2560;
                    m_draftCfg.outputHeight = 1440;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("3840x2160 (4K UHD)", is4k)) {
                    m_draftCfg.outputWidth = 3840;
                    m_draftCfg.outputHeight = 2160;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Kare Hızı (FPS)");
        {
            char fpsBuf[32]{};
            std::snprintf(fpsBuf, sizeof(fpsBuf), "%u FPS", m_draftCfg.fps);
            if (ImGui::BeginCombo("##FpsCombo", fpsBuf)) {
                if (ImGui::Selectable("30 FPS", m_draftCfg.fps == 30)) {
                    m_draftCfg.fps = 30;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("60 FPS", m_draftCfg.fps == 60)) {
                    m_draftCfg.fps = 60;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                if (ImGui::Selectable("120 FPS", m_draftCfg.fps == 120)) {
                    m_draftCfg.fps = 120;
                    m_draftCfg.activePreset = QualityPreset::Custom;
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Önizleme Kalitesi");
        {
            auto prevName = [](PreviewQuality q) -> const char* {
                switch (q) {
                    case PreviewQuality::Low360p:      return "Performans (360p - Ultra Hafif)";
                    case PreviewQuality::Balanced720p: return "Dengeli (720p HD)";
                    case PreviewQuality::High1080p:    return "Yüksek (1080p Full HD)";
                    case PreviewQuality::UltraSource:  return "Ultra (Kaynak / 4K Tam Kalite)";
                    default:                           return "Yüksek (1080p Full HD)";
                }
            };
            if (ImGui::BeginCombo("##PrevQualCombo", prevName(m_draftCfg.previewQuality))) {
                const PreviewQuality opts[4] = {
                    PreviewQuality::Low360p,
                    PreviewQuality::Balanced720p,
                    PreviewQuality::High1080p,
                    PreviewQuality::UltraSource
                };
                for (PreviewQuality q : opts) {
                    const bool sel = (m_draftCfg.previewQuality == q);
                    if (ImGui::Selectable(prevName(q), sel)) {
                        m_draftCfg.previewQuality = q;
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
        }

        NextGridRow("Fare İmleci");
        ImGui::Checkbox("İmleci yakala", &m_draftCfg.captureCursor);

        EndSettingsGrid();
    }
}

void SettingsModal::RenderHotkeysTab(const ObsTheme::Fonts& fonts) {
    using ObsTheme::Sp;
    PollHotkeyCapture();

    auto drawHotkeyRow = [&](const char* label, uint32_t& vkRef, HotkeyTarget target) {
        NextGridRow(label);
        const bool isListening = (m_listeningHotkey == target);
        const float clearW = std::max(Sp(86.0f), ImGui::CalcTextSize("Temizle").x + Sp(22.0f));
        const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
        const float availRight = (std::max)(Sp(120.0f), ImGui::GetContentRegionAvail().x - CtrlRightPad());
        const float keyBtnW = std::max(Sp(110.0f), availRight - clearW - spacing);

        std::string keyText = isListening
            ? std::string("Kombinasyona basın... (Esc: İptal)")
            : FormatVkName(vkRef);

        if (isListening) {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
        }

        ImGui::PushID(static_cast<int>(target));
        if (ImGui::Button(keyText.c_str(), ImVec2(keyBtnW, 0.0f))) {
            if (isListening) {
                m_listeningHotkey = HotkeyTarget::None;
            } else {
                m_listeningHotkey = target;
                for (int vk = 0; vk < 256; ++vk) {
                    m_prevKeyStates[vk] = (::GetAsyncKeyState(vk) & 0x8000) != 0;
                }
            }
        }
        if (isListening) {
            ImGui::PopStyleColor(4);
        }

        ImGui::SameLine(0.0f, spacing);
        if (ImGui::Button("Temizle", ImVec2(clearW, 0.0f))) {
            vkRef = 0;
            if (isListening) {
                m_listeningHotkey = HotkeyTarget::None;
            }
        }
        ImGui::PopID();
    };

    if (BeginSettingsGrid("##HotkeysGrid")) {
        drawHotkeyRow("Kaydı Başlat / Durdur", m_draftCfg.hotkeyRecordToggle, HotkeyTarget::RecordToggle);
        drawHotkeyRow("Kaydı Duraklat / Devam Et", m_draftCfg.hotkeyPauseToggle, HotkeyTarget::PauseToggle);
        drawHotkeyRow("Mikrofonu Sustur / Aç", m_draftCfg.hotkeyMicMute, HotkeyTarget::MicMute);
        EndSettingsGrid();
    }

    ImGui::Spacing();
    BeginSettingsSection("Canlı Kayıt Makro Kısayolları (Başlangıçta Kapalı)", fonts);

    ImGui::Checkbox("Canlı kayıt tuş kombinasyonlarını etkinleştir", &m_draftCfg.liveMacrosEnabled);
    ImGui::Spacing();

    ImGui::BeginDisabled(!m_draftCfg.liveMacrosEnabled);
    if (BeginSettingsGrid("##MacroHotkeysGrid")) {
        NextGridRow("Kırpma Süresi (F11)");
        int trimSec = static_cast<int>(std::clamp(m_draftCfg.hotkeyTrimSeconds, 3u, 15u));
        ImGui::SetNextItemWidth(-CtrlRightPad());
        if (ImGui::SliderInt("##TrimSecSlider", &trimSec, 3, 15, "%d sn")) {
            m_draftCfg.hotkeyTrimSeconds = static_cast<uint32_t>(trimSec);
        }

        drawHotkeyRow("2x Hızlandır (Aç/Kapa)", m_draftCfg.hotkeySpeed2x, HotkeyTarget::Speed2x);
        drawHotkeyRow("4x Hızlandır (Aç/Kapa)", m_draftCfg.hotkeySpeed4x, HotkeyTarget::Speed4x);
        drawHotkeyRow("Son N Saniyeyi Kırp", m_draftCfg.hotkeyTrimLast, HotkeyTarget::TrimLast);
        drawHotkeyRow("Son 10 Saniyeyi Kırp", m_draftCfg.hotkeyTrimLast10, HotkeyTarget::TrimLast10);
        drawHotkeyRow("Anlık Ekran Görüntüsü (PNG)", m_draftCfg.hotkeyScreenshot, HotkeyTarget::Screenshot);
        drawHotkeyRow("Önemli An İşareti Ekle", m_draftCfg.hotkeyBookmark, HotkeyTarget::Bookmark);
        drawHotkeyRow("Kayıt Dosyasını Böl", m_draftCfg.hotkeySplitFile, HotkeyTarget::SplitFile);
        drawHotkeyRow("Stüdyo Ses Modu (Aç/Kapa)", m_draftCfg.hotkeyStudioVoice, HotkeyTarget::StudioVoice);
        drawHotkeyRow("Gizlilik Siyah Ekranı", m_draftCfg.hotkeyPrivacyBlackout, HotkeyTarget::PrivacyBlackout);
        EndSettingsGrid();
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    const float resetBtnW = std::max(Sp(210.0f), ImGui::CalcTextSize("Varsayılan Kısayolları Yükle").x + Sp(26.0f));
    if (ImGui::Button("Varsayılan Kısayolları Yükle", ImVec2(resetBtnW, 0.0f))) {
        const AppConfig defaults{};
        m_draftCfg.hotkeyRecordToggle    = defaults.hotkeyRecordToggle;
        m_draftCfg.hotkeyPauseToggle     = defaults.hotkeyPauseToggle;
        m_draftCfg.hotkeyMicMute         = defaults.hotkeyMicMute;
        m_draftCfg.hotkeyTrimSeconds     = defaults.hotkeyTrimSeconds;
        m_draftCfg.hotkeySpeed2x         = defaults.hotkeySpeed2x;
        m_draftCfg.hotkeySpeed4x         = defaults.hotkeySpeed4x;
        m_draftCfg.hotkeyTrimLast        = defaults.hotkeyTrimLast;
        m_draftCfg.hotkeyTrimLast10      = defaults.hotkeyTrimLast10;
        m_draftCfg.hotkeyScreenshot      = defaults.hotkeyScreenshot;
        m_draftCfg.hotkeyBookmark        = defaults.hotkeyBookmark;
        m_draftCfg.hotkeySplitFile       = defaults.hotkeySplitFile;
        m_draftCfg.hotkeyStudioVoice     = defaults.hotkeyStudioVoice;
        m_draftCfg.hotkeyPrivacyBlackout = defaults.hotkeyPrivacyBlackout;
        m_listeningHotkey = HotkeyTarget::None;
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    ImGui::TextWrapped(
        "Raw Input teknolojisi sayesinde F12, F11, PrintScreen ve Ctrl / Alt / Shift kombinasyonları "
        "tüm oyun ve uygulamalarda çalışır; bastığınızda yalnızca sizin duyduğunuz sesli bildirim çalar.");
    ImGui::PopStyleColor();
}

void SettingsModal::RenderVirtualDevicesTab(
    const UiDevicesState& devices,
    const VirtualDevicesUiState& virtualDev,
    SettingsModalActions& actions) {
    using ObsTheme::Sp;
    (void)devices;

    // Virtual Camera card (zero external driver dependencies)
    const float vcamCardH = ImGui::GetFrameHeight() * 3.0f + ImGui::GetTextLineHeightWithSpacing() * 5.2f + Sp(46.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(12.0f)));
    ImGui::BeginChild(
        "##VCamCard",
        ImVec2(0.0f, vcamCardH),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();

    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::Text);
    ImGui::TextUnformatted("Sanal Kamera (OBS-Lite Virtual Camera - DirectShow)");
    ImGui::PopStyleColor();
    ImGui::Separator();

    const char* regText = "Henüz Kurulmadı (Başlatınca Otomatik Kurulur)";
    if (virtualDev.vcamRegStatus == 2) {
        regText = "Kurulu (Sistem Geneli - Chrome, Discord, Zoom, Teams Uyumlu)";
    } else if (virtualDev.vcamRegStatus == 1) {
        regText = "Kurulu (Kullanıcı Düzeyi - Tarayıcı/Discord için Sistem Geneli Kur önerilir)";
    }

    if (BeginSettingsGrid("##VCamGrid", 3.5f)) {
        NextGridRow("Kamera Durumu");
        if (virtualDev.vcamActive) {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::GreenLit);
            ImGui::Text("Aktif (1280x720 @ 30 FPS YUY2  •  %llu kare gönderildi)",
                static_cast<unsigned long long>(virtualDev.vcamFramesSent));
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
            ImGui::TextUnformatted("Kapalı (Ana ekrandan veya buradan tek tıkla başlatın)");
            ImGui::PopStyleColor();
        }

        NextGridRow("Windows Kayıt Durumu");
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
        ImGui::TextWrapped("%s", regText);
        ImGui::PopStyleColor();
        EndSettingsGrid();
    }

    ImGui::Spacing();
    if (virtualDev.vcamActive) {
        ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
        if (ImGui::Button("Sanal Kamerayı Durdur")) {
            actions.toggleVirtualCam = true;
        }
        ImGui::PopStyleColor(4);
    } else {
        if (ImGui::Button("Sanal Kamerayı Başlat")) {
            actions.toggleVirtualCam = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Sistem Geneli Kur (UAC - Önerilen)")) {
        actions.registerVirtualCamAdmin = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Kullanıcı Kur (UAC'siz)")) {
        actions.registerVirtualCamUser = true;
    }
    if (virtualDev.vcamRegStatus != 0) {
        ImGui::SameLine();
        if (ImGui::Button("Kaydı Kaldır")) {
            actions.unregisterVirtualCam = true;
        }
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    ImGui::TextWrapped(
        "İpucu: Harici program veya sürücü gerektirmez. Discord, Zoom, OBS veya tarayıcıda "
        "kamera olarak 'OBS-Lite Virtual Camera' seçebilirsiniz.");
    ImGui::PopStyleColor();

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void SettingsModal::RenderPerformanceTab() {
    using ObsTheme::Sp;
    if (BeginSettingsGrid("##PerformanceGrid")) {
        NextGridRow("Kayıt Sırasında Önizleme");
        ImGui::Checkbox("Kayıt sırasında canlı önizlemeyi duraklat", &m_draftCfg.autoPausePreviewOnRecord);

        NextGridRow("Önizleme Durumu");
        ImGui::Checkbox("Canlı önizleme etkin", &m_draftCfg.previewEnabled);

        EndSettingsGrid();
    }

    ImGui::Spacing();
    const float notesH = ImGui::GetTextLineHeightWithSpacing() * 4.5f + Sp(26.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(14.0f), Sp(10.0f)));
    ImGui::BeginChild(
        "##T480sPerfNotes",
        ImVec2(0.0f, notesH),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextLight);
    ImGui::TextUnformatted("GPU Hızlandırma ve Sistem Optimizasyonu:");
    ImGui::PopStyleColor();
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
    ImGui::BulletText("Sıfır Kopya (Zero-Copy) DXGI -> NV12 GPU hattı tüm NVIDIA NVENC, AMD AMF ve Intel QSV kartlarda çalışır.");
    ImGui::BulletText("Kayıtta önizlemeyi duraklatmak dahili GPU'larda bellek bant genişliğini korur.");
    ImGui::BulletText("Harici ekran kartlarında (NVENC/AMF) 4K UHD 60 FPS HEVC + Stüdyo Ses Modu sıfır takılma ile kullanılabilir.");
    ImGui::PopStyleColor();
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    if (ImGui::Button("Hafif Laptop Profili (720p60 QSV)")) {
        ApplyQualityPreset(m_draftCfg, QualityPreset::MinecraftPerformance);
        m_draftCfg.autoPausePreviewOnRecord = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Harici GPU 4K60 Profili (NVENC / AMF / QSV HEVC)")) {
        ApplyQualityPreset(m_draftCfg, QualityPreset::Uhd4k60);
        m_draftCfg.autoPausePreviewOnRecord = false;
    }
}

SettingsModalActions SettingsModal::Render(
    const UiDevicesState& devices,
    const VirtualDevicesUiState& virtualDev,
    const TelemetrySnapshot& telemetry,
    const MeterSnapshot& micMeter,
    const ObsTheme::Fonts& fonts,
    const AppConfig& liveCfg) {
    using ObsTheme::Sp;
    (void)liveCfg;
    SettingsModalActions actions;
    if (!m_isOpen) {
        return actions;
    }

    auto closeAndCancel = [&]() {
        m_isOpen = false;
        m_listeningHotkey = HotkeyTarget::None;
        actions.stopMicMonitor = true;
        if (m_audioPreviewActive) {
            actions.revertAudioPreview = true;
            m_audioPreviewActive = false;
        }
        m_monitorError.clear();
    };

    if (m_requestOpenPopup) {
        ImGui::OpenPopup("Ayarlar##SettingsModal");
        m_requestOpenPopup = false;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float maxW = vp ? std::max(Sp(520.0f), vp->Size.x * 0.92f) : Sp(880.0f);
    const float maxH = vp ? std::max(Sp(380.0f), vp->Size.y * 0.92f) : Sp(680.0f);
    const float defW = std::min(Sp(880.0f), maxW);
    const float defH = std::min(Sp(680.0f), maxH);
    if (vp) {
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSize(ImVec2(defW, defH), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(std::min(Sp(660.0f), maxW), std::min(Sp(420.0f), maxH)),
        ImVec2(maxW, maxH));

    bool modalOpen = true;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ObsTheme::BgWindow);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(16.0f), Sp(14.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(10.0f), Sp(8.0f)));
    const bool visible = ImGui::BeginPopupModal(
        "Ayarlar##SettingsModal",
        &modalOpen,
        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    if (!visible) {
        if (!modalOpen) {
            closeAndCancel();
        }
        return actions;
    }

    // Escape closes modal unless currently capturing a hotkey
    if (m_listeningHotkey == HotkeyTarget::None && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        closeAndCancel();
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return actions;
    }

    const ImGuiStyle& st = ImGui::GetStyle();
    const float footerBtnH = std::max(Sp(30.0f), ImGui::GetFrameHeight() + Sp(4.0f));
    const float footerH = footerBtnH + st.ItemSpacing.y * 2.0f + Sp(6.0f);
    const float bodyH = std::max(Sp(140.0f), ImGui::GetContentRegionAvail().y - footerH);

    // Top main split: Left category list + Right settings pane
    ImGui::BeginChild(
        "##SettingsBody",
        ImVec2(0.0f, bodyH),
        ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    RenderCategoryList(fonts);

    ImGui::SameLine(0.0f, Sp(12.0f));

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgBase);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(20.0f), Sp(16.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(10.0f), Sp(8.0f)));
    ImGui::BeginChild(
        "##SettingsContentPane",
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    switch (m_category) {
        case SettingsCategory::General:
            BeginSettingsSection("Genel", fonts);
            RenderGeneralTab();
            break;
        case SettingsCategory::Output:
            BeginSettingsSection("Çıkış", fonts);
            RenderOutputTab(actions);
            break;
        case SettingsCategory::Audio:
            BeginSettingsSection("Ses", fonts);
            RenderAudioTab(devices, telemetry, micMeter, fonts, actions);
            break;
        case SettingsCategory::Video:
            BeginSettingsSection("Video", fonts);
            RenderVideoTab(devices, actions);
            break;
        case SettingsCategory::VirtualDevices:
            BeginSettingsSection("Sanal Kamera", fonts);
            RenderVirtualDevicesTab(devices, virtualDev, actions);
            break;
        case SettingsCategory::Hotkeys:
            BeginSettingsSection("Kısayollar", fonts);
            RenderHotkeysTab(fonts);
            break;
        case SettingsCategory::Performance:
            BeginSettingsSection("Performans", fonts);
            RenderPerformanceTab();
            break;
        default:
            break;
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::EndChild();

    // Pinned Footer buttons: Tamam / İptal / Uygula
    ImGui::Separator();

    const float btnW = Sp(100.0f);
    const float spacing = Sp(10.0f);
    const float totalBtnsW = btnW * 3.0f + spacing * 2.0f;
    const float availX = ImGui::GetContentRegionAvail().x;
    if (availX > totalBtnsW) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + availX - totalBtnsW);
    }

    ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
    ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
    if (ImGui::Button("Tamam", ImVec2(btnW, footerBtnH))) {
        actions.applied = true;
        actions.stopMicMonitor = true;
        m_audioPreviewActive = false;
        m_monitorError.clear();
        m_isOpen = false;
        m_listeningHotkey = HotkeyTarget::None;
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(4);

    ImGui::SameLine(0.0f, spacing);
    if (ImGui::Button("İptal", ImVec2(btnW, footerBtnH))) {
        closeAndCancel();
        ImGui::CloseCurrentPopup();
    }

    ImGui::SameLine(0.0f, spacing);
    if (ImGui::Button("Uygula", ImVec2(btnW, footerBtnH))) {
        actions.applied = true;
        m_audioPreviewActive = false;
        m_lastPreviewAudioCfg = m_draftCfg;
    }

    if (!modalOpen) {
        closeAndCancel();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
    return actions;
}

} // namespace obslite
