#include "ui/main_window.h"
#include "ui/obs_icons.h"
#include "ui/vu_meter.h"
#include "virtual/virtual_cam_sender.h"

#ifdef small
#undef small
#endif

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

namespace obslite {

namespace {

inline float DockHeaderH()  { return std::max(ObsTheme::Sp(30.0f), ImGui::GetTextLineHeight() + ObsTheme::Sp(12.0f)); }
inline float DockIconBtnSz() { return std::max(ObsTheme::Sp(22.0f), ImGui::GetFrameHeight()); }
inline float DockToolbarH() { return DockIconBtnSz() + ObsTheme::Sp(10.0f); }
inline float DockGap()      { return ObsTheme::Sp(10.0f); }
inline float DockOuterPad() { return ObsTheme::Sp(12.0f); }

void FormatDurationHMS(double elapsedSec, char* outBuf, size_t outBufSize) {
    const int totalSec = static_cast<int>(std::max(0.0, elapsedSec));
    const int hrs = totalSec / 3600;
    const int mins = (totalSec % 3600) / 60;
    const int secs = totalSec % 60;
    std::snprintf(outBuf, outBufSize, "%02d:%02d:%02d", hrs, mins, secs);
}

bool BeginObsDock(
    const char* id,
    const char* title,
    float width,
    float height,
    const ObsTheme::Fonts& fonts) {
    using ObsTheme::Sp;
    const float headerH = DockHeaderH();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgBase);
    const bool outerOpen = ImGui::BeginChild(
        id,
        ImVec2(width, height),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    if (!outerOpen) {
        return false;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const float rounding = ImGui::GetStyle().ChildRounding;

    // Dock header strip (#323540) with 1px bottom border (#3C404D)
    dl->AddRectFilled(
        ImVec2(winPos.x + 1.0f, winPos.y + 1.0f),
        ImVec2(winPos.x + winSize.x - 1.0f, winPos.y + headerH),
        ObsTheme::Grey5U32,
        std::max(0.0f, rounding - 1.0f),
        ImDrawFlags_RoundCornersTop);
    dl->AddLine(
        ImVec2(winPos.x, winPos.y + headerH),
        ImVec2(winPos.x + winSize.x, winPos.y + headerH),
        ObsTheme::BorderU32,
        1.0f);

    ImFont* headerFont = fonts.bold ? fonts.bold : ImGui::GetFont();
    const float headerFontSize = headerFont ? headerFont->FontSize : ImGui::GetFontSize();
    const ImVec2 textSize = headerFont ? headerFont->CalcTextSizeA(headerFontSize, FLT_MAX, 0.0f, title) : ImGui::CalcTextSize(title);
    dl->AddText(
        headerFont,
        headerFontSize,
        ImVec2(winPos.x + Sp(12.0f), winPos.y + (headerH - textSize.y) * 0.5f),
        ObsTheme::TextLightU32,
        title);

    ImGui::SetCursorPos(ImVec2(0.0f, headerH));
    return true;
}

void EndObsDock() {
    ImGui::EndChild();
}

bool DrawCenteredButtonWithIcon(
    const char* id,
    const char* label,
    const ImVec2& size,
    void (*drawIcon)(ImDrawList*, ImVec2, float, ImU32),
    ImU32 iconCol,
    ImU32 textCol = 0) {
    using ObsTheme::Sp;
    const bool pressed = ImGui::Button(id, size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 bMin = ImGui::GetItemRectMin();
    const ImVec2 bMax = ImGui::GetItemRectMax();
    const float bH = bMax.y - bMin.y;

    const ImVec2 labelSize = ImGui::CalcTextSize(label);
    const float iconSize = Sp(13.0f);
    const float gap = Sp(7.0f);
    const float totalW = (drawIcon ? (iconSize + gap) : 0.0f) + labelSize.x;
    const float startX = bMin.x + std::max(Sp(8.0f), ((bMax.x - bMin.x) - totalW) * 0.5f);
    const float midY = (bMin.y + bMax.y) * 0.5f;

    dl->PushClipRect(bMin, bMax, true);
    if (drawIcon) {
        drawIcon(dl, ImVec2(startX + iconSize * 0.5f, midY), iconSize, iconCol);
    }

    const float textX = startX + (drawIcon ? (iconSize + gap) : 0.0f);
    const float textY = bMin.y + (bH - labelSize.y) * 0.5f;
    const ImU32 resolvedTextCol = (textCol != 0) ? textCol : ObsTheme::TextU32;
    dl->AddText(ImVec2(textX, textY), resolvedTextCol, label);
    dl->PopClipRect();
    return pressed;
}

} // namespace

void ObsMainWindow::OpenSettings(const AppConfig& cfg, SettingsCategory category) {
    m_settingsModal.Open(cfg, category);
}

void ObsMainWindow::OpenWelcome(
    const AppConfig& cfg,
    const std::string& detectedEncoder,
    const std::string& primaryMonitorDesc) {
    m_welcomeModal.Open(cfg, detectedEncoder, primaryMonitorDesc);
}

void ObsMainWindow::NotifyOutputFolderBrowsed(const std::wstring& dir) {
    m_settingsModal.UpdateOutputDirectory(dir);
}

void ObsMainWindow::RenderMenuBar(
    AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const VirtualDevicesUiState& virtualDev,
    const MainWindowCallbacks& cb) {
    if (!ImGui::BeginMenuBar()) {
        return;
    }

    if (ImGui::BeginMenu("Dosya")) {
        if (ImGui::MenuItem("Kayıtları Aç")) {
            if (cb.onOpenRecordingsFolder) cb.onOpenRecordingsFolder();
        }
        if (ImGui::MenuItem("Son Kaydı Oynat", nullptr, false, !telemetry.lastOutputFile.empty())) {
            if (cb.onPlayLastRecording) cb.onPlayLastRecording();
        }
        if (ImGui::MenuItem("Kayıt Klasörünü Değiştir...")) {
            if (cb.onBrowseOutputFolder) cb.onBrowseOutputFolder();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Ayarlar")) {
            m_settingsModal.Open(cfg, SettingsCategory::General);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Çıkış", "Alt+F4")) {
            if (cb.onExitRequested) cb.onExitRequested();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Düzenle")) {
        if (ImGui::MenuItem("Ayarlar")) {
            m_settingsModal.Open(cfg, SettingsCategory::General);
        }
        if (ImGui::MenuItem("Aygıtları Yenile")) {
            if (cb.onRefreshDevices) cb.onRefreshDevices();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Fare İmleci Yakala", nullptr, &cfg.captureCursor)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Masaüstü Sesi Sustur", nullptr, &cfg.desktopMuted)) {
            if (cb.onAudioLevelsChanged) cb.onAudioLevelsChanged();
        }
        if (ImGui::MenuItem("Mikrofonu Sustur", nullptr, &cfg.micMuted)) {
            if (cb.onAudioLevelsChanged) cb.onAudioLevelsChanged();
        }
        if (ImGui::MenuItem("Gürültü Kapısı (Noise Gate)", nullptr, &cfg.micNoiseGateEnabled)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        if (ImGui::MenuItem("Konuşurken Oyun Sesini Kıs (Ducking)", nullptr, &cfg.desktopDuckingEnabled)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Görünüm")) {
        if (ImGui::BeginMenu("Tema (Görünüm Modu)")) {
            if (ImGui::MenuItem("Koyu Tema (OBS Yami)", nullptr, cfg.theme == AppTheme::Dark)) {
                if (cfg.theme != AppTheme::Dark) {
                    cfg.theme = AppTheme::Dark;
                    if (cb.onThemeChanged) cb.onThemeChanged();
                }
            }
            if (ImGui::MenuItem("Açık Tema (Mat Beyaz)", nullptr, cfg.theme == AppTheme::Light)) {
                if (cfg.theme != AppTheme::Light) {
                    cfg.theme = AppTheme::Light;
                    if (cb.onThemeChanged) cb.onThemeChanged();
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        ImGui::MenuItem("İstatistikler", nullptr, &m_statsOpen);
        if (ImGui::MenuItem("Oyun İçi Kayıt Göstergesi (Videoda Görünmez)", nullptr, &cfg.showRecordingOverlay)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Kısayol Sesli Bildirimleri", nullptr, &cfg.playHotkeySounds)) {
            if (cb.onLayoutChanged) cb.onLayoutChanged();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Canlı Önizlemeyi Etkinleştir", nullptr, &cfg.previewEnabled)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Kayıtta Önizlemeyi Otomatik Duraklat", nullptr, &cfg.autoPausePreviewOnRecord)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::BeginMenu("Önizleme Kalitesi")) {
            auto pqItem = [&](const char* label, PreviewQuality pq) {
                if (ImGui::MenuItem(label, nullptr, cfg.previewQuality == pq)) {
                    cfg.previewQuality = pq;
                    if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
                }
            };
            pqItem("Düşük (360p — Ultra Hafif)", PreviewQuality::Low360p);
            pqItem("Dengeli (720p — HD)", PreviewQuality::Balanced720p);
            pqItem("Yüksek (1080p — Önerilen)", PreviewQuality::High1080p);
            pqItem("Ultra (4K / Kaynak Kalite)", PreviewQuality::UltraSource);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Ekran Yakalama (DXGI DDA)", nullptr, cfg.captureMode == CaptureMode::DisplayDXGI)) {
            cfg.captureMode = CaptureMode::DisplayDXGI;
            if (cfg.activeSceneIndex == 1) cfg.activeSceneIndex = 0;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Pencere Yakalama (WGC)", nullptr, cfg.captureMode == CaptureMode::WindowWGC)) {
            cfg.captureMode = CaptureMode::WindowWGC;
            cfg.activeSceneIndex = 1;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Profil")) {
        auto presetItem = [&](const char* label, QualityPreset preset) {
            const bool active = (cfg.activePreset == preset);
            if (ImGui::MenuItem(label, nullptr, active)) {
                ApplyQualityPreset(cfg, preset);
                if (cb.onApplyPreset) {
                    cb.onApplyPreset(preset);
                }
            }
        };

        presetItem("Minecraft Performans (720p60 HW)", QualityPreset::MinecraftPerformance);
        presetItem("Full HD Dengeli (1080p30 HW)", QualityPreset::FullHdBalanced);
        presetItem("Full HD 60 FPS (1080p60 HW)", QualityPreset::FullHd60Fast);
        presetItem("HEVC Kompakt (1080p30 HEVC)", QualityPreset::HevcCompact);
        presetItem("2K QHD 60 FPS (1440p60 HW)", QualityPreset::Qhd1440p60);
        presetItem("4K UHD 30 FPS (2160p30 HW)", QualityPreset::Uhd4k30);
        presetItem("4K UHD 60 FPS (2160p60 HEVC)", QualityPreset::Uhd4k60);

        if (cfg.activePreset == QualityPreset::Custom) {
            ImGui::Separator();
            ImGui::MenuItem("Özel Profil", nullptr, true, false);
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Ses Stüdyosu")) {
        if (ImGui::MenuItem("Stüdyo Ses Modu (Broadcast)", nullptr, &cfg.studioVoiceEnabled)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        ImGui::Separator();
        ImGui::BeginDisabled(!cfg.studioVoiceEnabled);
        if (ImGui::MenuItem("Spektral Gürültü Engelleme", nullptr, &cfg.micSpectralDenoise)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        if (ImGui::MenuItem("80 Hz Dip Filtre (High-Pass)", nullptr, &cfg.micHighPass80Hz)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        if (ImGui::MenuItem("Yayın Stüdyo EQ", nullptr, &cfg.micStudioEq)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        if (ImGui::MenuItem("Vokal Kompresör", nullptr, &cfg.micCompressor)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        ImGui::EndDisabled();
        ImGui::Separator();
        if (ImGui::MenuItem("Gürültü Kapısı (Noise Gate)", nullptr, &cfg.micNoiseGateEnabled)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        if (ImGui::MenuItem("Konuşurken Oyun Sesini Kıs (Ducking)", nullptr, &cfg.desktopDuckingEnabled)) {
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Stüdyo Ses Ayarları...")) {
            m_settingsModal.Open(cfg, SettingsCategory::Audio);
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Sanal Kamera")) {
        if (ImGui::MenuItem("Sanal Kamera (OBS-Lite Virtual Camera)", nullptr, virtualDev.vcamActive)) {
            if (cb.onToggleVirtualCam) cb.onToggleVirtualCam();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Sanal Kamerayı Sistem Geneline Kur (UAC - Tarayıcılar İçin)")) {
            if (cb.onRegisterVirtualCam) cb.onRegisterVirtualCam(true);
        }
        if (ImGui::MenuItem("Sanal Kamerayı Kullanıcıya Kur (UAC'siz)")) {
            if (cb.onRegisterVirtualCam) cb.onRegisterVirtualCam(false);
        }
        if (ImGui::MenuItem("Sanal Kamera Ayarları...")) {
            m_settingsModal.Open(cfg, SettingsCategory::VirtualDevices);
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("Yardım")) {
        if (ImGui::MenuItem("Karşılama Ekranı (Hızlı Kurulum)...")) {
            char monSummary[96]{};
            std::snprintf(monSummary, sizeof(monSummary), "%ux%u @ %u FPS", cfg.outputWidth, cfg.outputHeight, cfg.fps);
            m_welcomeModal.Open(cfg, telemetry.activeEncoderName, monSummary);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Donanım Bilgisi ve Hakkında")) {
            m_requestOpenAbout = true;
        }
        ImGui::EndMenu();
    }

    ImGui::EndMenuBar();
}

void ObsMainWindow::RenderPreviewCanvas(
    AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    void* previewSrv,
    uint32_t previewW,
    uint32_t previewH,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float height) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgPreview);
    const bool open = ImGui::BeginChild(
        "##PreviewCanvasRegion",
        ImVec2(0.0f, height),
        ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (!open) {
        ImGui::EndChild();
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 regionPos = ImGui::GetWindowPos();
    const ImVec2 regionSize = ImGui::GetWindowSize();

    // Subtle bottom hairline separating preview canvas from dock area
    dl->AddLine(
        ImVec2(regionPos.x, regionPos.y + regionSize.y - 1.0f),
        ImVec2(regionPos.x + regionSize.x, regionPos.y + regionSize.y - 1.0f),
        ObsTheme::BorderU32,
        1.0f);

    float topMargin = 14.0f;
    if (!telemetry.lastError.empty()) {
        const float bannerH = 26.0f;
        dl->AddRectFilled(
            regionPos,
            ImVec2(regionPos.x + regionSize.x, regionPos.y + bannerH),
            IM_COL32(158, 31, 50, 255));
        dl->AddLine(
            ImVec2(regionPos.x, regionPos.y + bannerH),
            ImVec2(regionPos.x + regionSize.x, regionPos.y + bannerH),
            ObsTheme::RedLitU32,
            1.0f);
        ImFont* errFont = fonts.small ? fonts.small : ImGui::GetFont();
        const float errFontSize = errFont ? errFont->FontSize : ImGui::GetFontSize();
        dl->AddText(
            errFont,
            errFontSize,
            ImVec2(regionPos.x + 12.0f, regionPos.y + (bannerH - errFontSize) * 0.5f),
            ObsTheme::TextOnPrimaryU32,
            telemetry.lastError.c_str());
        topMargin += bannerH;
    }

    const float padX = 18.0f;
    const float padBot = 14.0f;
    const float boxW = std::max(40.0f, regionSize.x - padX * 2.0f);
    const float boxH = std::max(40.0f, regionSize.y - topMargin - padBot);

    const bool isRecOrPaused =
        (telemetry.state == RecordState::Recording ||
         telemetry.state == RecordState::Paused ||
         telemetry.state == RecordState::Starting);
    const bool autoPaused = cfg.autoPausePreviewOnRecord && isRecOrPaused;
    const bool showLive = (previewSrv != nullptr) && cfg.previewEnabled && !autoPaused;

    float aspect = 16.0f / 9.0f;
    if (showLive && previewW > 0 && previewH > 0) {
        aspect = static_cast<float>(previewW) / static_cast<float>(previewH);
    } else if (cfg.outputWidth > 0 && cfg.outputHeight > 0) {
        aspect = static_cast<float>(cfg.outputWidth) / static_cast<float>(cfg.outputHeight);
    }

    float fitW = boxW;
    float fitH = fitW / aspect;
    if (fitH > boxH) {
        fitH = boxH;
        fitW = fitH * aspect;
    }

    const ImVec2 fitPos(
        std::floor(regionPos.x + padX + (boxW - fitW) * 0.5f),
        std::floor(regionPos.y + topMargin + (boxH - fitH) * 0.5f));
    const ImVec2 fitEnd(fitPos.x + fitW, fitPos.y + fitH);

    if (showLive) {
        ImGui::SetCursorScreenPos(fitPos);
        const ImTextureID texId = static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(previewSrv));
        ImGui::Image(texId, ImVec2(fitW, fitH));
        dl->AddRect(fitPos, fitEnd, ObsTheme::BorderU32, 0.0f, 0, 1.0f);

        // Interactive overlay selection, drag-to-move, and corner resize handles on canvas
        if (!cfg.overlays.empty() && fitW > 16.0f && fitH > 16.0f) {
            using ObsTheme::Sp;
            auto findOverlayById = [&](uint32_t id) -> SceneOverlayConfig* {
                if (id == 0) return nullptr;
                for (auto& o : cfg.overlays) {
                    if (o.id == id) return &o;
                }
                return nullptr;
            };
            auto overlayRect = [&](const SceneOverlayConfig& o, ImVec2& rMin, ImVec2& rMax) {
                rMin = ImVec2(fitPos.x + o.normX * fitW, fitPos.y + o.normY * fitH);
                rMax = ImVec2(rMin.x + o.normW * fitW, rMin.y + o.normH * fitH);
            };

            const ImVec2 mp = ImGui::GetMousePos();
            const bool insideCanvas =
                (mp.x >= fitPos.x - 8.0f && mp.x <= fitEnd.x + 8.0f &&
                 mp.y >= fitPos.y - 8.0f && mp.y <= fitEnd.y + 8.0f);
            const float handleHalf = Sp(4.5f);
            const float hitTol = Sp(8.0f);

            SceneOverlayConfig* selOv = findOverlayById(m_selectedOverlayId);
            if (selOv && !selOv->visible) {
                selOv = nullptr;
            }

            if (m_dragMode == OverlayDragMode::None && insideCanvas &&
                ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                OverlayDragMode nextMode = OverlayDragMode::None;
                if (selOv && !selOv->locked) {
                    ImVec2 rMin{}, rMax{};
                    overlayRect(*selOv, rMin, rMax);
                    auto nearPt = [&](ImVec2 p) {
                        return std::abs(mp.x - p.x) <= hitTol && std::abs(mp.y - p.y) <= hitTol;
                    };
                    if (nearPt(rMin)) nextMode = OverlayDragMode::ResizeTL;
                    else if (nearPt(ImVec2(rMax.x, rMin.y))) nextMode = OverlayDragMode::ResizeTR;
                    else if (nearPt(ImVec2(rMin.x, rMax.y))) nextMode = OverlayDragMode::ResizeBL;
                    else if (nearPt(rMax)) nextMode = OverlayDragMode::ResizeBR;
                }

                if (nextMode != OverlayDragMode::None && selOv) {
                    m_dragMode = nextMode;
                    m_dragStartMouse = mp;
                    m_dragOrigX = selOv->normX;
                    m_dragOrigY = selOv->normY;
                    m_dragOrigW = selOv->normW;
                    m_dragOrigH = selOv->normH;
                } else {
                    bool hitAny = false;
                    for (int i = static_cast<int>(cfg.overlays.size()) - 1; i >= 0; --i) {
                        auto& cand = cfg.overlays[static_cast<size_t>(i)];
                        if (!cand.visible) continue;
                        ImVec2 rMin{}, rMax{};
                        overlayRect(cand, rMin, rMax);
                        if (mp.x >= rMin.x && mp.x <= rMax.x && mp.y >= rMin.y && mp.y <= rMax.y) {
                            m_selectedOverlayId = cand.id;
                            selOv = &cand;
                            hitAny = true;
                            if (!cand.locked) {
                                m_dragMode = OverlayDragMode::Move;
                                m_dragStartMouse = mp;
                                m_dragOrigX = cand.normX;
                                m_dragOrigY = cand.normY;
                                m_dragOrigW = cand.normW;
                                m_dragOrigH = cand.normH;
                            }
                            break;
                        }
                    }
                    if (!hitAny && mp.x >= fitPos.x && mp.x <= fitEnd.x && mp.y >= fitPos.y && mp.y <= fitEnd.y) {
                        m_selectedOverlayId = 0;
                        selOv = nullptr;
                    }
                }
            }

            static double s_lastOverlayDragSync = 0.0;
            bool dragUpdated = false;
            if (m_dragMode != OverlayDragMode::None) {
                selOv = findOverlayById(m_selectedOverlayId);
                if (!selOv || selOv->locked || !selOv->visible || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    m_dragMode = OverlayDragMode::None;
                    if (cb.onOverlaysChanged) cb.onOverlaysChanged();
                } else {
                    const float dx = (mp.x - m_dragStartMouse.x) / fitW;
                    const float dy = (mp.y - m_dragStartMouse.y) / fitH;
                    const float snapX = 6.0f / fitW;
                    const float snapY = 6.0f / fitH;
                    if (m_dragMode == OverlayDragMode::Move) {
                        float nx = std::clamp(m_dragOrigX + dx, 0.0f, std::max(0.0f, 1.0f - selOv->normW));
                        float ny = std::clamp(m_dragOrigY + dy, 0.0f, std::max(0.0f, 1.0f - selOv->normH));
                        if (nx < snapX) nx = 0.0f;
                        else if (std::abs((nx + selOv->normW) - 1.0f) < snapX) nx = std::max(0.0f, 1.0f - selOv->normW);
                        if (ny < snapY) ny = 0.0f;
                        else if (std::abs((ny + selOv->normH) - 1.0f) < snapY) ny = std::max(0.0f, 1.0f - selOv->normH);
                        if (std::abs(nx - selOv->normX) > 1e-4f || std::abs(ny - selOv->normY) > 1e-4f) {
                            selOv->normX = nx;
                            selOv->normY = ny;
                            dragUpdated = true;
                        }
                    } else {
                        const float canvasAspect = fitW / fitH;
                        const float ovAspect = std::max(0.1f, selOv->aspect);
                        float newW = m_dragOrigW;
                        float newH = m_dragOrigH;
                        float newX = m_dragOrigX;
                        float newY = m_dragOrigY;
                        const bool fromLeft = (m_dragMode == OverlayDragMode::ResizeTL || m_dragMode == OverlayDragMode::ResizeBL);
                        const bool fromTop = (m_dragMode == OverlayDragMode::ResizeTL || m_dragMode == OverlayDragMode::ResizeTR);
                        const float rawW = fromLeft ? (m_dragOrigW - dx) : (m_dragOrigW + dx);
                        const float maxW = fromLeft ? (m_dragOrigX + m_dragOrigW) : (1.0f - m_dragOrigX);
                        const float maxH = fromTop ? (m_dragOrigY + m_dragOrigH) : (1.0f - m_dragOrigY);
                        newW = std::clamp(rawW, 0.06f, std::max(0.06f, maxW));
                        if (!ImGui::GetIO().KeyShift) {
                            newH = newW * canvasAspect / ovAspect;
                            if (newH > maxH && maxH > 0.05f) {
                                newH = maxH;
                                newW = std::clamp(newH * ovAspect / std::max(0.1f, canvasAspect), 0.06f, maxW);
                            }
                            if (newH < 0.05f) {
                                newH = 0.05f;
                                newW = std::clamp(newH * ovAspect / std::max(0.1f, canvasAspect), 0.06f, maxW);
                            }
                        } else {
                            const float rawH = fromTop ? (m_dragOrigH - dy) : (m_dragOrigH + dy);
                            newH = std::clamp(rawH, 0.05f, std::max(0.05f, maxH));
                        }
                        if (fromLeft) newX = (m_dragOrigX + m_dragOrigW) - newW;
                        if (fromTop) newY = (m_dragOrigY + m_dragOrigH) - newH;
                        if (std::abs(newX - selOv->normX) > 1e-4f || std::abs(newY - selOv->normY) > 1e-4f ||
                            std::abs(newW - selOv->normW) > 1e-4f || std::abs(newH - selOv->normH) > 1e-4f) {
                            selOv->normX = std::clamp(newX, 0.0f, 1.0f - newW);
                            selOv->normY = std::clamp(newY, 0.0f, 1.0f - newH);
                            selOv->normW = newW;
                            selOv->normH = newH;
                            dragUpdated = true;
                        }
                    }
                    const double nowT = ImGui::GetTime();
                    if (dragUpdated && (nowT - s_lastOverlayDragSync) > 0.04) {
                        s_lastOverlayDragSync = nowT;
                        if (cb.onOverlaysChanged) cb.onOverlaysChanged();
                    }
                }
            }

            // Draw bounding box + handles on selected visible overlay
            selOv = findOverlayById(m_selectedOverlayId);
            if (selOv && selOv->visible) {
                ImVec2 rMin{}, rMax{};
                overlayRect(*selOv, rMin, rMax);
                const ImU32 frameCol = selOv->locked ? ObsTheme::TextMutedU32 : ObsTheme::PrimaryLightU32;
                dl->AddRect(rMin, rMax, frameCol, 0.0f, 0, 2.0f);
                if (!selOv->locked) {
                    const ImVec2 corners[4] = {
                        rMin,
                        ImVec2(rMax.x, rMin.y),
                        ImVec2(rMin.x, rMax.y),
                        rMax
                    };
                    for (const ImVec2& c : corners) {
                        const ImVec2 hMin(c.x - handleHalf, c.y - handleHalf);
                        const ImVec2 hMax(c.x + handleHalf, c.y + handleHalf);
                        dl->AddRectFilled(hMin, hMax, ObsTheme::PrimaryLightU32);
                        dl->AddRect(hMin, hMax, ObsTheme::BorderU32, 0.0f, 0, 1.0f);
                    }
                }
            }
        }
    } else {
        // Matte 16:9 canvas placeholder (zero neon glow; always dark cinema backing)
        dl->AddRectFilled(fitPos, fitEnd, IM_COL32(0x18, 0x1A, 0x22, 0xFF));
        dl->AddRect(fitPos, fitEnd, IM_COL32(0x2B, 0x2E, 0x38, 0xFF), 0.0f, 0, 1.0f);

        const ImVec2 center((fitPos.x + fitEnd.x) * 0.5f, (fitPos.y + fitEnd.y) * 0.5f);
        const char* titleMsg = "Görüntü kaynağı bekleniyor...";
        const char* subMsg = "Sağ tıklayarak yakalama ve önizleme seçeneklerini açabilirsiniz";
        constexpr ImU32 kCanvasIconCol  = IM_COL32(0x6E, 0x76, 0x8A, 0xFF);
        constexpr ImU32 kCanvasTitleCol = IM_COL32(0xE6, 0xE9, 0xF0, 0xFF);
        constexpr ImU32 kCanvasSubCol   = IM_COL32(0x9C, 0xA4, 0xB6, 0xFF);
        if (autoPaused) {
            titleMsg = "Önizleme Kayıt Sırasında Duraklatıldı (GPU Tasarrufu)";
            subMsg = "Kayıt arka planda devam ediyor - sağ tık ile önizlemeyi açabilirsiniz";
            ObsIcons::DrawPause(dl, ImVec2(center.x, center.y - 24.0f), 26.0f, kCanvasIconCol);
        } else if (!cfg.previewEnabled) {
            titleMsg = "Önizleme Devre Dışı";
            subMsg = "Sağ tıklayarak canlı önizlemeyi etkinleştirebilirsiniz";
            ObsIcons::DrawMonitor(dl, ImVec2(center.x, center.y - 24.0f), 28.0f, kCanvasIconCol);
        } else {
            ObsIcons::DrawMonitor(dl, ImVec2(center.x, center.y - 24.0f), 28.0f, kCanvasIconCol);
        }

        ImFont* titleFont = fonts.bold ? fonts.bold : ImGui::GetFont();
        const float titleSizePx = titleFont ? titleFont->FontSize : ImGui::GetFontSize();
        const ImVec2 tSz = titleFont ? titleFont->CalcTextSizeA(titleSizePx, FLT_MAX, 0.0f, titleMsg) : ImGui::CalcTextSize(titleMsg);
        dl->AddText(
            titleFont,
            titleSizePx,
            ImVec2(center.x - tSz.x * 0.5f, center.y + 4.0f),
            kCanvasTitleCol,
            titleMsg);

        ImFont* subFont = fonts.small ? fonts.small : ImGui::GetFont();
        const float subSizePx = subFont ? subFont->FontSize : ImGui::GetFontSize();
        const ImVec2 sSz = subFont ? subFont->CalcTextSizeA(subSizePx, FLT_MAX, 0.0f, subMsg) : ImGui::CalcTextSize(subMsg);
        dl->AddText(
            subFont,
            subSizePx,
            ImVec2(center.x - sSz.x * 0.5f, center.y + 4.0f + tSz.y + 4.0f),
            kCanvasSubCol,
            subMsg);
    }

    if (ImGui::BeginPopupContextWindow("##PreviewContextMenu", ImGuiPopupFlags_MouseButtonRight)) {
        if (ImGui::MenuItem("Önizlemeyi Etkinleştir", nullptr, &cfg.previewEnabled)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Kayıt Sırasında Önizlemeyi Duraklat", nullptr, &cfg.autoPausePreviewOnRecord)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::BeginMenu("Önizleme Kalitesi")) {
            auto pqItem = [&](const char* label, PreviewQuality pq) {
                if (ImGui::MenuItem(label, nullptr, cfg.previewQuality == pq)) {
                    cfg.previewQuality = pq;
                    if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
                }
            };
            pqItem("Düşük (360p — Ultra Hafif)", PreviewQuality::Low360p);
            pqItem("Dengeli (720p — HD)", PreviewQuality::Balanced720p);
            pqItem("Yüksek (1080p — Önerilen)", PreviewQuality::High1080p);
            pqItem("Ultra (4K / Kaynak Kalite)", PreviewQuality::UltraSource);
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Ekran Yakalama (DXGI DDA)", nullptr, cfg.captureMode == CaptureMode::DisplayDXGI)) {
            cfg.captureMode = CaptureMode::DisplayDXGI;
            if (cfg.activeSceneIndex == 1) cfg.activeSceneIndex = 0;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Pencere Yakalama (WGC)", nullptr, cfg.captureMode == CaptureMode::WindowWGC)) {
            cfg.captureMode = CaptureMode::WindowWGC;
            cfg.activeSceneIndex = 1;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Fare İmleci Yakala", nullptr, &cfg.captureCursor)) {
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Ayarlar...")) {
            m_settingsModal.Open(cfg, SettingsCategory::Video);
        }
        ImGui::EndPopup();
    }

    ImGui::EndChild();
}

void ObsMainWindow::RenderScenesDock(
    AppConfig& cfg,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float width,
    float height) {
    using ObsTheme::Sp;
    if (!BeginObsDock("##DockScenes", "Sahneler", width, height, fonts)) {
        EndObsDock();
        return;
    }

    const float toolbarH = DockToolbarH();
    const float iconBtn = DockIconBtnSz();
    const float rowH = std::max(Sp(24.0f), ImGui::GetFrameHeight() + Sp(2.0f));
    const float listH = std::max(Sp(40.0f), ImGui::GetContentRegionAvail().y - toolbarH);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(10.0f), Sp(8.0f)));
    ImGui::BeginChild("##ScenesList", ImVec2(0.0f, listH), ImGuiChildFlags_AlwaysUseWindowPadding);

    static constexpr const char* kScenes[] = {
        "Tam Ekran / Oyun",
        "Pencere Kaydı",
        "Masaüstü"
    };

    for (int i = 0; i < 3; ++i) {
        const bool selected = (cfg.activeSceneIndex == i);
        ImGui::PushID(i);
        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        const float rowW = ImGui::GetContentRegionAvail().x;
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Header, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ObsTheme::PrimaryDark);
        }
        if (ImGui::Selectable("##scene_row", selected, ImGuiSelectableFlags_None, ImVec2(0.0f, rowH))) {
            cfg.activeSceneIndex = i;
            cfg.captureMode = (i == 1) ? CaptureMode::WindowWGC : CaptureMode::DisplayDXGI;
            if (cb.onCaptureSettingsChanged) {
                cb.onCaptureSettingsChanged();
            }
        }
        if (selected) {
            ImGui::PopStyleColor(3);
        }
        ImDrawList* rdl = ImGui::GetWindowDrawList();
        rdl->PushClipRect(rowMin, ImVec2(rowMin.x + rowW - Sp(4.0f), rowMin.y + rowH), true);
        rdl->AddText(
            ImVec2(rowMin.x + Sp(10.0f), rowMin.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f),
            selected ? ObsTheme::TextOnPrimaryU32 : ObsTheme::TextLightU32,
            kScenes[i]);
        rdl->PopClipRect();
        ImGui::PopID();
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Bottom dock toolbar
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 barPos = ImGui::GetCursorScreenPos();
    const float barW = ImGui::GetContentRegionAvail().x;
    dl->AddLine(barPos, ImVec2(barPos.x + barW, barPos.y), ObsTheme::BorderU32, 1.0f);

    ImGui::SetCursorScreenPos(ImVec2(barPos.x + Sp(8.0f), barPos.y + (toolbarH - iconBtn) * 0.5f));
    if (ImGui::Button("##SceneAdd", ImVec2(iconBtn, iconBtn))) {
        cfg.activeSceneIndex = (cfg.activeSceneIndex + 1) % 3;
        cfg.captureMode = (cfg.activeSceneIndex == 1) ? CaptureMode::WindowWGC : CaptureMode::DisplayDXGI;
        if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
    }
    ObsIcons::DrawPlus(
        dl,
        ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f),
        Sp(12.0f),
        ObsTheme::TextLightU32);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Sonraki Sahneye Geç");
    }

    ImGui::SameLine(0.0f, Sp(4.0f));
    if (ImGui::Button("##SceneReset", ImVec2(iconBtn, iconBtn))) {
        cfg.activeSceneIndex = 0;
        cfg.captureMode = CaptureMode::DisplayDXGI;
        if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
    }
    ObsIcons::DrawMinus(
        dl,
        ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f),
        Sp(12.0f),
        ObsTheme::TextLightU32);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Varsayılan Sahneye Dön");
    }

    ImGui::SameLine(0.0f, Sp(4.0f));
    if (ImGui::Button("##SceneGear", ImVec2(iconBtn, iconBtn))) {
        m_settingsModal.Open(cfg, SettingsCategory::Video);
    }
    ObsIcons::DrawGear(
        dl,
        ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f),
        Sp(12.0f),
        ObsTheme::TextLightU32);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Sahne / Video Ayarları");
    }

    EndObsDock();
}

void ObsMainWindow::RenderSourcesDock(
    AppConfig& cfg,
    const UiDevicesState& devices,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float width,
    float height) {
    using ObsTheme::Sp;
    if (!BeginObsDock("##DockSources", "Kaynaklar", width, height, fonts)) {
        EndObsDock();
        return;
    }

    const float toolbarH = DockToolbarH();
    const float iconBtn = DockIconBtnSz();
    const float rowH = std::max(Sp(24.0f), ImGui::GetFrameHeight() + Sp(2.0f));
    const float listH = std::max(Sp(40.0f), ImGui::GetContentRegionAvail().y - toolbarH);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(10.0f), Sp(8.0f)));
    ImGui::BeginChild("##SourcesList", ImVec2(0.0f, listH), ImGuiChildFlags_AlwaysUseWindowPadding);

    ImDrawList* dl = ImGui::GetWindowDrawList();

    auto drawSourceRow = [&](
        const char* rowId,
        const char* text,
        bool selected,
        auto&& drawTypeIcon,
        bool eyeState,
        bool showLock,
        bool lockState,
        bool& outRowClicked,
        bool& outEyeClicked,
        bool& outLockClicked) {
        outRowClicked = false;
        outEyeClicked = false;
        outLockClicked = false;

        ImGui::PushID(rowId);
        const float rowW = ImGui::GetContentRegionAvail().x;
        const ImVec2 pMin = ImGui::GetCursorScreenPos();
        const float actionBtnW = std::max(Sp(20.0f), rowH - Sp(2.0f));
        const float reservedRight = showLock ? (actionBtnW * 2.0f + Sp(4.0f)) : (actionBtnW + Sp(2.0f));
        const float selectW = std::max(Sp(60.0f), rowW - reservedRight);

        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Header, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ObsTheme::PrimaryDark);
        }

        // Leave space on left for custom vector source icon
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::Selectable("##sel", selected, ImGuiSelectableFlags_None, ImVec2(selectW, rowH))) {
            outRowClicked = true;
        }
        if (selected) {
            ImGui::PopStyleColor(3);
        }

        const ImU32 rowIconCol = selected ? ObsTheme::TextOnPrimaryU32 : ObsTheme::TextLightU32;
        const ImU32 rowTextCol = selected
            ? ObsTheme::TextOnPrimaryU32
            : (eyeState ? ObsTheme::TextLightU32 : ObsTheme::TextMutedU32);
        const ImVec2 iconCenter(pMin.x + Sp(14.0f), pMin.y + rowH * 0.5f);
        dl->PushClipRect(pMin, ImVec2(pMin.x + selectW - Sp(2.0f), pMin.y + rowH), true);
        drawTypeIcon(dl, iconCenter, Sp(13.0f), rowIconCol);
        dl->AddText(
            ImVec2(pMin.x + Sp(28.0f), pMin.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f),
            rowTextCol,
            text);
        dl->PopClipRect();

        // Eye toggle button
        ImGui::SameLine(0.0f, Sp(2.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        if (ImGui::Button("##eye", ImVec2(actionBtnW, rowH))) {
            outEyeClicked = true;
        }
        {
            const ImVec2 bMin = ImGui::GetItemRectMin();
            const ImVec2 bMax = ImGui::GetItemRectMax();
            ObsIcons::DrawEye(
                dl,
                ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f),
                Sp(13.0f),
                eyeState ? ObsTheme::TextLightU32 : ObsTheme::TextMutedU32,
                eyeState);
        }

        if (showLock) {
            ImGui::SameLine(0.0f, Sp(2.0f));
            if (ImGui::Button("##lock", ImVec2(actionBtnW, rowH))) {
                outLockClicked = true;
            }
            const ImVec2 bMin = ImGui::GetItemRectMin();
            const ImVec2 bMax = ImGui::GetItemRectMax();
            ObsIcons::DrawLock(
                dl,
                ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f),
                Sp(12.0f),
                lockState ? ObsTheme::PrimaryLightU32 : ObsTheme::TextMutedU32,
                lockState);
        }
        ImGui::PopStyleColor(2);
        ImGui::PopID();
    };

    bool openOverlayProps = false;
    int overlayActionSwapA = -1;
    int overlayActionSwapB = -1;
    int overlayActionRemove = -1;

    // Scene overlay layers (topmost layer shown at the top of Kaynaklar list)
    for (int idx = static_cast<int>(cfg.overlays.size()) - 1; idx >= 0; --idx) {
        auto& ov = cfg.overlays[static_cast<size_t>(idx)];
        bool rowClick = false, eyeClick = false, lockClick = false;
        char rowId[32]{};
        std::snprintf(rowId, sizeof(rowId), "ov_%u", ov.id);
        const std::string ovUtf8 = ov.name.empty()
            ? std::string(ov.type == OverlaySourceType::Webcam ? "Kamera" : "Görsel")
            : ObsTheme::WideToUtf8(ov.name);
        const std::string label =
            std::string(ov.type == OverlaySourceType::Webcam ? "[Kamera] " : "[Görsel] ") + ovUtf8;
        auto iconFn = (ov.type == OverlaySourceType::Webcam)
            ? ObsIcons::DrawCamera
            : ObsIcons::DrawImage;
        const float rowMinY = ImGui::GetCursorScreenPos().y;
        drawSourceRow(
            rowId,
            label.c_str(),
            m_selectedOverlayId == ov.id,
            iconFn,
            ov.visible,
            true,
            ov.locked,
            rowClick,
            eyeClick,
            lockClick);
        const float rowMaxY = ImGui::GetItemRectMax().y;
        if (rowClick) {
            m_selectedOverlayId = ov.id;
        }
        if (ImGui::IsWindowHovered() &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
            ImGui::GetMousePos().y >= rowMinY &&
            ImGui::GetMousePos().y <= rowMaxY) {
            m_selectedOverlayId = ov.id;
            openOverlayProps = true;
        }
        if (eyeClick) {
            ov.visible = !ov.visible;
            if (cb.onOverlaysChanged) cb.onOverlaysChanged();
        }
        if (lockClick) {
            ov.locked = !ov.locked;
            if (cb.onOverlaysChanged) cb.onOverlaysChanged();
        }
    }

    // Video capture source
    {
        bool rowClick = false, eyeClick = false, lockClick = false;
        const char* srcTitle = (cfg.captureMode == CaptureMode::DisplayDXGI)
            ? "Ekran Yakalama (DXGI)"
            : "Pencere Yakalama (WGC)";
        auto typeIcon = (cfg.captureMode == CaptureMode::WindowWGC)
            ? ObsIcons::DrawWindow
            : ((cfg.activeSceneIndex == 0) ? ObsIcons::DrawGamepad : ObsIcons::DrawMonitor);
        drawSourceRow(
            "video_src",
            srcTitle,
            m_selectedOverlayId == 0,
            typeIcon,
            cfg.previewEnabled,
            true,
            m_sourceLocked,
            rowClick,
            eyeClick,
            lockClick);

        if (rowClick) {
            m_selectedOverlayId = 0;
        }
        if (eyeClick) {
            cfg.previewEnabled = !cfg.previewEnabled;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (lockClick) {
            m_sourceLocked = !m_sourceLocked;
        }
    }

    // Row 2: Desktop Audio source
    {
        bool rowClick = false, eyeClick = false, lockClick = false;
        auto drawDeskIcon = [&](ImDrawList* d, ImVec2 c, float s, ImU32 col) {
            ObsIcons::DrawSpeaker(d, c, s, cfg.desktopMuted ? ObsTheme::RedLitU32 : col, cfg.desktopMuted);
        };
        drawSourceRow(
            "desk_src",
            "Masaüstü Sesi",
            false,
            drawDeskIcon,
            cfg.captureDesktopAudio,
            false,
            false,
            rowClick,
            eyeClick,
            lockClick);
        if (eyeClick) {
            cfg.captureDesktopAudio = !cfg.captureDesktopAudio;
            if (cb.onApplySettings) {
                cb.onApplySettings(cfg);
            } else if (cb.onAudioLevelsChanged) {
                cb.onAudioLevelsChanged();
            }
        }
    }

    // Row 3: Microphone source
    {
        bool rowClick = false, eyeClick = false, lockClick = false;
        auto drawMicIcon = [&](ImDrawList* d, ImVec2 c, float s, ImU32 col) {
            ObsIcons::DrawMic(d, c, s, cfg.micMuted ? ObsTheme::RedLitU32 : col, cfg.micMuted);
        };
        drawSourceRow(
            "mic_src",
            "Mikrofon / Aux",
            false,
            drawMicIcon,
            cfg.captureMicAudio,
            false,
            false,
            rowClick,
            eyeClick,
            lockClick);
        if (eyeClick) {
            cfg.captureMicAudio = !cfg.captureMicAudio;
            if (cb.onApplySettings) {
                cb.onApplySettings(cfg);
            } else if (cb.onAudioLevelsChanged) {
                cb.onAudioLevelsChanged();
            }
        }
    }

    // Quick target picker (Monitor or Window) inside Kaynaklar
    ImGui::Spacing();
    ImGui::BeginDisabled(m_sourceLocked);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (cfg.captureMode == CaptureMode::DisplayDXGI) {
        char monPreview[128] = "Ekran 1 (Birincil)";
        for (const auto& m : devices.monitors) {
            if (m.index == cfg.monitorIndex) {
                std::snprintf(
                    monPreview,
                    sizeof(monPreview),
                    "Ekran %d (%dx%d)%s",
                    m.index + 1,
                    m.width,
                    m.height,
                    m.isPrimary ? " [Birincil]" : "");
                break;
            }
        }
        if (ImGui::BeginCombo("##QuickMonitor", monPreview)) {
            if (devices.monitors.empty()) {
                ImGui::Selectable("Ekran 1 (Birincil)", true);
            } else {
                for (const auto& m : devices.monitors) {
                    const std::string monName = ObsTheme::WideToUtf8(m.name);
                    char item[160]{};
                    std::snprintf(
                        item,
                        sizeof(item),
                        "Ekran %d: %s (%dx%d)##qm_%d",
                        m.index + 1,
                        monName.empty() ? "Monitör" : monName.c_str(),
                        m.width,
                        m.height,
                        m.index);
                    const bool sel = (m.index == cfg.monitorIndex);
                    if (ImGui::Selectable(item, sel)) {
                        cfg.monitorIndex = m.index;
                        if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
    } else {
        std::string winPreview = cfg.targetWindowTitle.empty()
            ? std::string("Hedef pencere seçin...")
            : ObsTheme::WideToUtf8(cfg.targetWindowTitle);
        if (ImGui::BeginCombo("##QuickWindow", winPreview.c_str())) {
            if (devices.windows.empty()) {
                ImGui::TextDisabled("Pencere listesi boş (Yenile)");
            } else {
                for (size_t i = 0; i < devices.windows.size(); ++i) {
                    const auto& w = devices.windows[i];
                    const std::string proc = ObsTheme::WideToUtf8(w.processName);
                    const std::string title = ObsTheme::WideToUtf8(w.title);
                    char item[512]{};
                    std::snprintf(item, sizeof(item), "[%s] %s##qw_%zu", proc.c_str(), title.c_str(), i);
                    const bool sel = (w.hwnd != 0 && w.hwnd == cfg.targetHwnd);
                    if (ImGui::Selectable(item, sel)) {
                        cfg.targetHwnd = w.hwnd;
                        cfg.targetWindowTitle = w.title;
                        if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
    }
    ImGui::EndDisabled();

    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Bottom sources toolbar
    const ImVec2 barPos = ImGui::GetCursorScreenPos();
    const float barW = ImGui::GetContentRegionAvail().x;
    dl->AddLine(barPos, ImVec2(barPos.x + barW, barPos.y), ObsTheme::BorderU32, 1.0f);

    int selectedOverlayIdx = -1;
    for (int i = 0; i < static_cast<int>(cfg.overlays.size()); ++i) {
        if (cfg.overlays[static_cast<size_t>(i)].id == m_selectedOverlayId) {
            selectedOverlayIdx = i;
            break;
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(barPos.x + Sp(8.0f), barPos.y + (toolbarH - iconBtn) * 0.5f));
    if (ImGui::Button("##SourceModePopupBtn", ImVec2(iconBtn, iconBtn))) {
        ImGui::OpenPopup("##SourceModeMenu");
    }
    ObsIcons::DrawPlus(
        dl,
        ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f),
        Sp(12.0f),
        ObsTheme::TextLightU32);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Kaynak / Katman Ekle");
    }

    if (ImGui::BeginPopup("##SourceModeMenu")) {
        if (ImGui::MenuItem("Görüntü / Fotoğraf Ekle (PNG / JPG)...")) {
            if (cb.onAddImageOverlay) cb.onAddImageOverlay();
        }
        if (ImGui::BeginMenu("Kamera (Webcam) Ekle")) {
            auto addWebcamOverlay = [&](const std::wstring& camName, const std::wstring& camSymLink) {
                SceneOverlayConfig ov;
                ov.id = std::max(1u, cfg.nextOverlayId++);
                ov.type = OverlaySourceType::Webcam;
                ov.name = camName.empty() ? L"Kamera (PiP)" : camName;
                ov.pathOrSymLink = camSymLink;
                const float canvasAspect = (cfg.outputHeight > 0 && cfg.outputWidth > 0)
                    ? (static_cast<float>(cfg.outputWidth) / static_cast<float>(cfg.outputHeight))
                    : (16.0f / 9.0f);
                ov.aspect = 16.0f / 9.0f;
                ov.normW = 0.24f;
                ov.normH = std::clamp(ov.normW * canvasAspect / ov.aspect, 0.08f, 0.60f);
                ov.normX = std::clamp(0.96f - ov.normW, 0.02f, 0.98f - ov.normW);
                ov.normY = std::clamp(0.94f - ov.normH, 0.02f, 0.98f - ov.normH);
                ov.opacity = 1.0f;
                ov.visible = true;
                ov.locked = false;
                ov.mirrorX = true;
                m_selectedOverlayId = ov.id;
                cfg.overlays.push_back(std::move(ov));
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            };
            if (devices.webcams.empty()) {
                if (ImGui::MenuItem("Varsayılan Kamera Ekle (PiP)")) {
                    addWebcamOverlay(L"Varsayılan Kamera", L"");
                }
            } else {
                for (size_t wi = 0; wi < devices.webcams.size(); ++wi) {
                    const auto& cam = devices.webcams[wi];
                    const std::string cName = ObsTheme::WideToUtf8(cam.name);
                    char itemLbl[256]{};
                    std::snprintf(itemLbl, sizeof(itemLbl), "%s##cam_%zu", cName.c_str(), wi);
                    if (ImGui::MenuItem(itemLbl)) {
                        addWebcamOverlay(cam.name, cam.symLink);
                    }
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Ekran Yakalama (DXGI DDA)", nullptr, cfg.captureMode == CaptureMode::DisplayDXGI)) {
            cfg.captureMode = CaptureMode::DisplayDXGI;
            if (cfg.activeSceneIndex == 1) cfg.activeSceneIndex = 0;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        if (ImGui::MenuItem("Pencere Yakalama (WGC)", nullptr, cfg.captureMode == CaptureMode::WindowWGC)) {
            cfg.captureMode = CaptureMode::WindowWGC;
            cfg.activeSceneIndex = 1;
            if (cb.onCaptureSettingsChanged) cb.onCaptureSettingsChanged();
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine(0.0f, Sp(4.0f));
    ImGui::BeginDisabled(selectedOverlayIdx < 0);
    if (ImGui::Button("##SourceRemoveBtn", ImVec2(iconBtn, iconBtn))) {
        overlayActionRemove = selectedOverlayIdx;
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        ObsIcons::DrawMinus(
            dl,
            ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f),
            Sp(12.0f),
            (selectedOverlayIdx >= 0) ? ObsTheme::TextLightU32 : ObsTheme::TextMutedU32);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Seçili Katmanı Kaldır");
    }

    ImGui::SameLine(0.0f, Sp(4.0f));
    if (ImGui::Button("##SourceGear", ImVec2(iconBtn, iconBtn))) {
        if (selectedOverlayIdx >= 0) {
            openOverlayProps = true;
        } else {
            m_settingsModal.Open(cfg, SettingsCategory::Video);
        }
    }
    ObsIcons::DrawGear(
        dl,
        ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f),
        Sp(12.0f),
        ObsTheme::TextLightU32);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(selectedOverlayIdx >= 0 ? "Seçili Katman Özellikleri" : "Video Kaynak Ayarları");
    }

    ImGui::SameLine(0.0f, Sp(6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Sp(10.0f), Sp(1.0f)));
    if (ImGui::Button("Yenile", ImVec2(0.0f, iconBtn))) {
        if (cb.onRefreshDevices) cb.onRefreshDevices();
    }
    ImGui::PopStyleVar();

    if (openOverlayProps && selectedOverlayIdx >= 0) {
        ImGui::OpenPopup("##OverlayPropsPopup");
    }
    if (ImGui::BeginPopup("##OverlayPropsPopup")) {
        if (selectedOverlayIdx >= 0 && selectedOverlayIdx < static_cast<int>(cfg.overlays.size())) {
            auto& ov = cfg.overlays[static_cast<size_t>(selectedOverlayIdx)];
            const std::string ovUtf8 = ov.name.empty() ? "Katman" : ObsTheme::WideToUtf8(ov.name);
            ImGui::TextUnformatted(ovUtf8.c_str());
            ImGui::Separator();

            int opPct = static_cast<int>(std::lround(ov.opacity * 100.0f));
            ImGui::SetNextItemWidth(Sp(160.0f));
            if (ImGui::SliderInt("Opaklık", &opPct, 10, 100, "%d%%")) {
                ov.opacity = static_cast<float>(opPct) / 100.0f;
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }
            if (ImGui::Checkbox("Yatay Çevir (Ayna)", &ov.mirrorX)) {
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }

            const float canvasAspect = (cfg.outputHeight > 0 && cfg.outputWidth > 0)
                ? (static_cast<float>(cfg.outputWidth) / static_cast<float>(cfg.outputHeight))
                : (16.0f / 9.0f);
            auto setSizePreset = [&](float targetW) {
                ov.normW = targetW;
                ov.normH = std::clamp(ov.normW * canvasAspect / std::max(0.1f, ov.aspect), 0.05f, 0.90f);
                ov.normX = std::clamp(ov.normX, 0.0f, std::max(0.0f, 1.0f - ov.normW));
                ov.normY = std::clamp(ov.normY, 0.0f, std::max(0.0f, 1.0f - ov.normH));
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            };
            ImGui::TextDisabled("Boyut:");
            ImGui::SameLine();
            if (ImGui::SmallButton("Küçük")) setSizePreset(0.18f);
            ImGui::SameLine();
            if (ImGui::SmallButton("Orta")) setSizePreset(0.28f);
            ImGui::SameLine();
            if (ImGui::SmallButton("Büyük")) setSizePreset(0.42f);

            ImGui::TextDisabled("Konum:");
            if (ImGui::SmallButton("Sol Üst")) {
                ov.normX = 0.02f; ov.normY = 0.03f;
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Sağ Üst")) {
                ov.normX = std::max(0.0f, 0.98f - ov.normW); ov.normY = 0.03f;
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }
            if (ImGui::SmallButton("Sol Alt")) {
                ov.normX = 0.02f; ov.normY = std::max(0.0f, 0.97f - ov.normH);
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Sağ Alt")) {
                ov.normX = std::max(0.0f, 0.98f - ov.normW);
                ov.normY = std::max(0.0f, 0.97f - ov.normH);
                if (cb.onOverlaysChanged) cb.onOverlaysChanged();
            }

            ImGui::Separator();
            if (selectedOverlayIdx + 1 < static_cast<int>(cfg.overlays.size())) {
                if (ImGui::MenuItem("Katmanı Üste Taşı")) {
                    overlayActionSwapA = selectedOverlayIdx;
                    overlayActionSwapB = selectedOverlayIdx + 1;
                }
            }
            if (selectedOverlayIdx > 0) {
                if (ImGui::MenuItem("Katmanı Alta Taşı")) {
                    overlayActionSwapA = selectedOverlayIdx;
                    overlayActionSwapB = selectedOverlayIdx - 1;
                }
            }
            if (ImGui::MenuItem("Katmanı Kaldır")) {
                overlayActionRemove = selectedOverlayIdx;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    if (overlayActionSwapA >= 0 && overlayActionSwapB >= 0 &&
        overlayActionSwapA < static_cast<int>(cfg.overlays.size()) &&
        overlayActionSwapB < static_cast<int>(cfg.overlays.size())) {
        std::swap(
            cfg.overlays[static_cast<size_t>(overlayActionSwapA)],
            cfg.overlays[static_cast<size_t>(overlayActionSwapB)]);
        if (cb.onOverlaysChanged) cb.onOverlaysChanged();
    }
    if (overlayActionRemove >= 0 && overlayActionRemove < static_cast<int>(cfg.overlays.size())) {
        cfg.overlays.erase(cfg.overlays.begin() + overlayActionRemove);
        m_selectedOverlayId = 0;
        if (cb.onOverlaysChanged) cb.onOverlaysChanged();
    }

    EndObsDock();
}

void ObsMainWindow::RenderMixerDock(
    AppConfig& cfg,
    const MeterSnapshot& desktopMeter,
    const MeterSnapshot& micMeter,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float width,
    float height) {
    if (!BeginObsDock("##DockMixer", "Ses Karıştırıcısı", width, height, fonts)) {
        EndObsDock();
        return;
    }

    // Header pill toggle for Studio Broadcast Audio ("Mini Broadcast DSP") right inside the dock header strip
    {
        const char* pillLabel = cfg.studioVoiceEnabled ? "Stüdyo Ses: AÇIK" : "Stüdyo Ses: KAPALI";
        using ObsTheme::Sp;
        const float headerH = DockHeaderH();
        ImFont* smallFont = fonts.small ? fonts.small : ImGui::GetFont();
        if (smallFont) ImGui::PushFont(smallFont);
        const float textW = ImGui::CalcTextSize(pillLabel).x;
        const float pillW = std::max(Sp(122.0f), textW + Sp(18.0f));
        const float pillH = headerH - Sp(6.0f);
        const float pillX = std::max(Sp(140.0f), width - pillW - Sp(10.0f));

        ImGui::SetCursorPos(ImVec2(pillX, Sp(3.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Sp(6.0f), Sp(1.0f)));
        if (cfg.studioVoiceEnabled) {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
            ImGui::PushStyleColor(ImGuiCol_Border, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::BgBase);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::ButtonHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::ButtonDown);
            ImGui::PushStyleColor(ImGuiCol_Border, ObsTheme::Border);
            ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::Text);
        }
        if (ImGui::Button(pillLabel, ImVec2(pillW, pillH))) {
            cfg.studioVoiceEnabled = !cfg.studioVoiceEnabled;
            if (cb.onAudioDspChanged) cb.onAudioDspChanged();
        }
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar();
        if (smallFont) ImGui::PopFont();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Stüdyo Ses Modu: Spektral Gürültü Engelleme + EQ + Vokal Kompresör");
        }
        ImGui::SetCursorPos(ImVec2(0.0f, headerH));
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ObsTheme::Sp(14.0f), ObsTheme::Sp(9.0f)));
    ImGui::BeginChild("##MixerBody", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding);

    const MixerChannelActions deskAct = DrawObsMixerChannel(
        "desktop",
        "Masaüstü Sesi",
        false,
        cfg.desktopVolume,
        cfg.desktopMuted,
        desktopMeter,
        fonts);
    if (deskAct.volumeChanged || deskAct.muteToggled) {
        if (cb.onAudioLevelsChanged) cb.onAudioLevelsChanged();
    }
    if (deskAct.openSettings) {
        m_settingsModal.Open(cfg, SettingsCategory::Audio);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const MixerChannelActions micAct = DrawObsMixerChannel(
        "mic",
        "Mikrofon / Aux",
        true,
        cfg.micVolume,
        cfg.micMuted,
        micMeter,
        fonts);
    if (micAct.volumeChanged || micAct.muteToggled) {
        if (cb.onAudioLevelsChanged) cb.onAudioLevelsChanged();
    }
    if (micAct.openSettings) {
        m_settingsModal.Open(cfg, SettingsCategory::Audio);
    }

    ImGui::EndChild();
    ImGui::PopStyleVar();

    EndObsDock();
}

void ObsMainWindow::RenderControlsDock(
    const AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const VirtualDevicesUiState& virtualDev,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float width,
    float height) {
    using ObsTheme::Sp;
    if (!BeginObsDock("##DockControls", "Kontroller", width, height, fonts)) {
        EndObsDock();
        return;
    }

    const float spacingY = Sp(8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(12.0f), Sp(10.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(6.0f), spacingY));
    ImGui::BeginChild(
        "##ControlsBody",
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float availH = ImGui::GetContentRegionAvail().y;
    const float minBtnH = std::max(Sp(28.0f), ImGui::GetFrameHeight());
    const float maxBtnH = std::max(minBtnH + Sp(4.0f), Sp(38.0f));
    const float btnH = std::clamp(std::floor((availH - spacingY * 3.0f) / 4.0f), minBtnH, maxBtnH);
    const float totalButtonsH = btnH * 4.0f + spacingY * 3.0f;
    if (availH > totalButtonsH + Sp(4.0f)) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::floor((availH - totalButtonsH) * 0.5f));
    }
    const float availW = ImGui::GetContentRegionAvail().x;

    const bool isTransitioning =
        (telemetry.state == RecordState::Starting || telemetry.state == RecordState::Stopping);
    const bool isActiveRec =
        (telemetry.state == RecordState::Recording || telemetry.state == RecordState::Paused);
    const bool isPaused = (telemetry.state == RecordState::Paused);

    // 1. Record / Stop + Pause button row
    ImGui::BeginDisabled(isTransitioning);
    if (!isActiveRec) {
        const char* recLabel = (telemetry.state == RecordState::Starting)
            ? "Başlatılıyor..."
            : ((telemetry.state == RecordState::Stopping) ? "Kaydediliyor..." : "Kaydı Başlat");
        auto recDotFn = +[](ImDrawList* dl, ImVec2 c, float s, ImU32 col) {
            ObsIcons::DrawRecordDot(dl, c, s, col, true);
        };
        if (DrawCenteredButtonWithIcon(
                "##BtnRecordToggle",
                recLabel,
                ImVec2(availW, btnH),
                isTransitioning ? nullptr : recDotFn,
                ObsTheme::RedLitU32)) {
            if (cb.onStartStopRecord) cb.onStartStopRecord();
        }
    } else {
        const float pauseW = std::max(Sp(30.0f), btnH + Sp(4.0f));
        const float spacing = Sp(4.0f);
        const float stopW = std::max(Sp(60.0f), availW - pauseW - spacing);

        ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
        if (DrawCenteredButtonWithIcon(
                "##BtnRecordStop",
                "Kaydı Durdur",
                ImVec2(stopW, btnH),
                nullptr,
                0,
                ObsTheme::TextOnPrimaryU32)) {
            if (cb.onStartStopRecord) cb.onStartStopRecord();
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine(0.0f, spacing);
        if (isPaused) {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
        }
        if (ImGui::Button("##PauseToggle", ImVec2(pauseW, btnH))) {
            if (cb.onPauseResumeRecord) cb.onPauseResumeRecord();
        }
        if (isPaused) {
            ImGui::PopStyleColor(3);
        }
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 bMin = ImGui::GetItemRectMin();
            const ImVec2 bMax = ImGui::GetItemRectMax();
            ObsIcons::DrawPause(
                dl,
                ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f),
                btnH * 0.56f,
                isPaused ? ObsTheme::TextOnPrimaryU32 : ObsTheme::TextU32);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("%s", isPaused ? "Devam Et" : "Duraklat");
            }
        }
    }
    ImGui::EndDisabled();

    // 2. Virtual Camera toggle
    {
        const bool vcamOn = virtualDev.vcamActive;
        if (vcamOn) {
            ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
        }
        if (DrawCenteredButtonWithIcon(
                "##BtnVirtualCam",
                vcamOn ? "Sanal Kamera: AÇIK" : "Sanal Kamera",
                ImVec2(availW, btnH),
                ObsIcons::DrawCamera,
                vcamOn ? ObsTheme::TextOnPrimaryU32 : ObsTheme::TextLightU32,
                vcamOn ? ObsTheme::TextOnPrimaryU32 : 0)) {
            if (cb.onToggleVirtualCam) cb.onToggleVirtualCam();
        }
        if (vcamOn) {
            ImGui::PopStyleColor(3);
        }
    }

    // 3. Open Recordings Folder
    if (DrawCenteredButtonWithIcon(
            "##BtnOpenRecs",
            "Kayıtları Aç",
            ImVec2(availW, btnH),
            ObsIcons::DrawFolder,
            ObsTheme::TextLightU32)) {
        if (cb.onOpenRecordingsFolder) cb.onOpenRecordingsFolder();
    }

    // 5. Symmetrical 50% / 50% pair: Settings | Exit
    const float pairGap = Sp(6.0f);
    const float halfW = std::max(Sp(40.0f), std::floor((availW - pairGap) * 0.5f));
    const float rightHalfW = std::max(Sp(40.0f), availW - halfW - pairGap);
    if (DrawCenteredButtonWithIcon(
            "##BtnSettings",
            "Ayarlar",
            ImVec2(halfW, btnH),
            ObsIcons::DrawGear,
            ObsTheme::TextLightU32)) {
        m_settingsModal.Open(cfg, SettingsCategory::General);
    }
    ImGui::SameLine(0.0f, pairGap);
    if (DrawCenteredButtonWithIcon(
            "##BtnExit",
            "Çıkış",
            ImVec2(rightHalfW, btnH),
            ObsIcons::DrawExit,
            ObsTheme::TextLightU32)) {
        if (cb.onExitRequested) cb.onExitRequested();
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);

    EndObsDock();
}

void ObsMainWindow::RenderDockRow(
    AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const UiDevicesState& devices,
    const VirtualDevicesUiState& virtualDev,
    const MeterSnapshot& desktopMeter,
    const MeterSnapshot& micMeter,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb,
    float height) {
    using ObsTheme::Sp;
    const float outerPad = DockOuterPad();
    const float dockGap = DockGap();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(outerPad, outerPad));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgWindow);
    const bool open = ImGui::BeginChild(
        "##DockRowRegion",
        ImVec2(0.0f, height),
        ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (!open) {
        ImGui::EndChild();
        return;
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float innerW = std::max(Sp(400.0f), avail.x - dockGap * 3.0f);
    const float dockH = std::max(Sp(120.0f), avail.y);

    const float wScenes   = std::max(Sp(148.0f), std::floor(innerW * 0.16f));
    const float wSources  = std::max(Sp(210.0f), std::floor(innerW * 0.24f));
    const float wControls = std::max(Sp(192.0f), std::floor(innerW * 0.22f));
    const float wMixer    = std::max(Sp(220.0f), innerW - wScenes - wSources - wControls);

    RenderScenesDock(cfg, fonts, cb, wScenes, dockH);
    ImGui::SameLine(0.0f, dockGap);
    RenderSourcesDock(cfg, devices, fonts, cb, wSources, dockH);
    ImGui::SameLine(0.0f, dockGap);
    RenderMixerDock(cfg, desktopMeter, micMeter, fonts, cb, wMixer, dockH);
    ImGui::SameLine(0.0f, dockGap);
    RenderControlsDock(cfg, telemetry, virtualDev, fonts, cb, wControls, dockH);

    ImGui::EndChild();
}

void ObsMainWindow::RenderStatusBar(
    const AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const ObsTheme::Fonts& fonts,
    float height) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ObsTheme::BgBase);
    const bool open = ImGui::BeginChild(
        "##ObsStatusBar",
        ImVec2(0.0f, height),
        ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    if (!open) {
        ImGui::EndChild();
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 sz = ImGui::GetWindowSize();

    // Top 1px border (#3C404D)
    dl->AddLine(pos, ImVec2(pos.x + sz.x, pos.y), ObsTheme::BorderU32, 1.0f);

    ImFont* stFont = fonts.status ? fonts.status : ImGui::GetFont();
    const float stFontSize = stFont ? stFont->FontSize : ImGui::GetFontSize();
    const float textY = pos.y + (sz.y - stFontSize) * 0.5f;

    // Rightmost segments measured from right edge
    char fpsText[64]{};
    std::snprintf(fpsText, sizeof(fpsText), "%.2f / %u fps", telemetry.actualFps, cfg.fps);

    char ramText[64]{};
    std::snprintf(ramText, sizeof(ramText), "RAM: %.0f MB", telemetry.processRamMB);

    char cpuText[64]{};
    std::snprintf(cpuText, sizeof(cpuText), "CPU: %.1f%%", telemetry.processCpuPercent);

    char timeText[32]{};
    FormatDurationHMS(telemetry.elapsedSec, timeText, sizeof(timeText));

    char recText[64]{};
    ImU32 recDotCol = ObsTheme::TextMutedU32;
    ImU32 recTxtCol = ObsTheme::TextMutedU32;
    bool recDotFilled = false;
    switch (telemetry.state) {
        case RecordState::Recording:
            std::snprintf(recText, sizeof(recText), "REC: %s", timeText);
            recDotCol = ObsTheme::RedLitU32;
            recTxtCol = ObsTheme::TextU32;
            recDotFilled = true;
            break;
        case RecordState::Paused:
            std::snprintf(recText, sizeof(recText), "DURAKLATILDI: %s", timeText);
            recDotCol = ObsTheme::YellowLitU32;
            recTxtCol = ObsTheme::YellowLitU32;
            recDotFilled = true;
            break;
        case RecordState::Starting:
            std::snprintf(recText, sizeof(recText), "BAŞLATILIYOR...");
            recDotCol = ObsTheme::PrimaryLightU32;
            recTxtCol = ObsTheme::TextLightU32;
            recDotFilled = true;
            break;
        case RecordState::Stopping:
            std::snprintf(recText, sizeof(recText), "KAYDEDİLİYOR...");
            recDotCol = ObsTheme::PrimaryLightU32;
            recTxtCol = ObsTheme::TextLightU32;
            recDotFilled = true;
            break;
        case RecordState::Idle:
        default:
            std::snprintf(recText, sizeof(recText), "REC: 00:00:00");
            recDotCol = ObsTheme::TextMutedU32;
            recTxtCol = ObsTheme::TextMutedU32;
            recDotFilled = false;
            break;
    }

    auto calcW = [&](const char* s) -> float {
        return stFont ? stFont->CalcTextSizeA(stFontSize, FLT_MAX, 0.0f, s).x : ImGui::CalcTextSize(s).x;
    };

    using ObsTheme::Sp;
    const float pad = Sp(14.0f);
    const float wFps = std::max(Sp(112.0f), calcW(fpsText) + pad * 2.0f);
    const float wRam = std::max(Sp(98.0f), calcW(ramText) + pad * 2.0f);
    const float wCpu = std::max(Sp(88.0f), calcW(cpuText) + pad * 2.0f);

    char diskText[64]{};
    ImU32 diskCol = ObsTheme::TextLightU32;
    if ((telemetry.state == RecordState::Recording || telemetry.state == RecordState::Paused) && telemetry.currentRecordingBytes > 0) {
        const double recMB = static_cast<double>(telemetry.currentRecordingBytes) / (1024.0 * 1024.0);
        std::snprintf(diskText, sizeof(diskText), "%.1f MB | %.1f GB boş", recMB, telemetry.diskFreeGB);
    } else if (telemetry.diskFreeGB > 0.0) {
        std::snprintf(diskText, sizeof(diskText), "Disk: %.1f GB", telemetry.diskFreeGB);
    } else {
        std::snprintf(diskText, sizeof(diskText), "Disk: --");
    }
    if (telemetry.diskFreeGB > 0.0 && telemetry.diskFreeGB < 2.0) {
        diskCol = ObsTheme::RedLitU32;
    } else if (telemetry.diskFreeGB >= 2.0 && telemetry.diskFreeGB < 8.0) {
        diskCol = ObsTheme::YellowLitU32;
    }
    const float wDisk = std::max(Sp(106.0f), calcW(diskText) + pad * 2.0f);

    const float dotSpace = Sp(16.0f);
    const float wRec = std::max(Sp(122.0f), calcW(recText) + dotSpace + pad * 2.0f);

    const float xRight = pos.x + sz.x;
    const float xFps = xRight - wFps;
    const float xRam = xFps - wRam;
    const float xCpu = xRam - wCpu;
    const float xDisk = xCpu - wDisk;
    const float xRec = xDisk - wRec;

    // Vertical 1px dividers
    const float divTop = pos.y + Sp(4.0f);
    const float divBot = pos.y + sz.y - Sp(4.0f);
    dl->AddLine(ImVec2(xRec, divTop), ImVec2(xRec, divBot), ObsTheme::BorderU32, 1.0f);
    dl->AddLine(ImVec2(xDisk, divTop), ImVec2(xDisk, divBot), ObsTheme::BorderU32, 1.0f);
    dl->AddLine(ImVec2(xCpu, divTop), ImVec2(xCpu, divBot), ObsTheme::BorderU32, 1.0f);
    dl->AddLine(ImVec2(xRam, divTop), ImVec2(xRam, divBot), ObsTheme::BorderU32, 1.0f);
    dl->AddLine(ImVec2(xFps, divTop), ImVec2(xFps, divBot), ObsTheme::BorderU32, 1.0f);

    // Left badge: Active encoder + capture mode (+ active Virtual Cam / speed / blackout / toast)
    const char* encName = telemetry.activeEncoderName.empty() ? "Intel QSV H.264" : telemetry.activeEncoderName.c_str();
    const char* capName = telemetry.activeCaptureName.empty() ? "DXGI DDA" : telemetry.activeCaptureName.c_str();
    std::string badgeStr = std::string(encName) + " | " + capName;
    if (telemetry.virtualCamActive) {
        badgeStr += " | Sanal Kam";
    }
    if (telemetry.recordingSpeedMultiplier == 2) {
        badgeStr += " | 2x HIZ";
    } else if (telemetry.recordingSpeedMultiplier == 4) {
        badgeStr += " | 4x HIZ";
    }
    if (telemetry.privacyBlackoutActive) {
        badgeStr += " | GİZLİLİK";
    }
    if (!telemetry.lastMacroToast.empty()) {
        badgeStr += " | " + telemetry.lastMacroToast;
    }

    dl->PushClipRect(pos, ImVec2(std::max(pos.x + Sp(20.0f), xRec - Sp(6.0f)), pos.y + sz.y), true);
    dl->AddText(stFont, stFontSize, ImVec2(pos.x + pad, textY), ObsTheme::TextLightU32, badgeStr.c_str());
    dl->PopClipRect();

    // REC dot + timer
    ObsIcons::DrawRecordDot(dl, ImVec2(xRec + pad + Sp(5.0f), pos.y + sz.y * 0.5f), Sp(11.0f), recDotCol, recDotFilled);
    dl->AddText(stFont, stFontSize, ImVec2(xRec + pad + dotSpace, textY), recTxtCol, recText);

    // Disk, CPU, RAM, FPS
    dl->AddText(stFont, stFontSize, ImVec2(xDisk + pad, textY), diskCol, diskText);
    dl->AddText(stFont, stFontSize, ImVec2(xCpu + pad, textY), ObsTheme::TextLightU32, cpuText);
    dl->AddText(stFont, stFontSize, ImVec2(xRam + pad, textY), ObsTheme::TextLightU32, ramText);
    dl->AddText(stFont, stFontSize, ImVec2(xFps + pad, textY), ObsTheme::TextLightU32, fpsText);

    ImGui::EndChild();
}

void ObsMainWindow::RenderStatsWindow(
    const AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const ObsTheme::Fonts& fonts) {
    using ObsTheme::Sp;
    if (!m_statsOpen) {
        return;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float statsW = Sp(440.0f);
    const float statsH = Sp(390.0f);
    if (vp) {
        ImGui::SetNextWindowPos(
            ImVec2(vp->Pos.x + vp->Size.x - statsW - Sp(30.0f), vp->Pos.y + Sp(44.0f)),
            ImGuiCond_FirstUseEver);
    }
    ImGui::SetNextWindowSize(ImVec2(statsW, statsH), ImGuiCond_FirstUseEver);

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ObsTheme::BgBase);
    ImGui::PushStyleColor(ImGuiCol_TitleBg, ObsTheme::Grey5);
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ObsTheme::Grey5);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(16.0f), Sp(14.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(8.0f), Sp(8.0f)));

    if (ImGui::Begin("İstatistikler##ObsStatsWin", &m_statsOpen, ImGuiWindowFlags_NoCollapse)) {
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(Sp(8.0f), Sp(5.0f)));
        if (ImGui::BeginTable("##StatsTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch, 0.48f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.52f);

            auto row = [&](const char* k, const char* fmt, ...) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
                ImGui::TextUnformatted(k);
                ImGui::PopStyleColor();
                ImGui::TableSetColumnIndex(1);
                char buf[160]{};
                va_list args;
                va_start(args, fmt);
                std::vsnprintf(buf, sizeof(buf), fmt, args);
                va_end(args);
                ImGui::TextUnformatted(buf);
            };

            const uint64_t totalFrames = telemetry.encodedFrames + telemetry.droppedFrames;
            const double dropPct = (totalFrames > 0)
                ? (100.0 * static_cast<double>(telemetry.droppedFrames) / static_cast<double>(totalFrames))
                : 0.0;
            const double fileMB = static_cast<double>(telemetry.currentRecordingBytes) / (1024.0 * 1024.0);

            row("Kodlayıcı / Yakalama", "%s | %s",
                telemetry.activeEncoderName.c_str(), telemetry.activeCaptureName.c_str());
            row("Anlık FPS / Hedef", "%.2f / %u fps", telemetry.actualFps, cfg.fps);
            row("Ortalama GPU Ölçekleme", "%.2f ms", telemetry.avgGpuScaleMs);
            row("Kodlanan / Düşen Kare", "%llu / %llu (%.2f%%)",
                static_cast<unsigned long long>(telemetry.encodedFrames),
                static_cast<unsigned long long>(telemetry.droppedFrames),
                dropPct);
            row("Kayıt Dosya Boyutu", "%.2f MB", fileMB);
            row("Disk Boş Alan", "%.2f GB", telemetry.diskFreeGB);
            row("Süreç CPU / RAM", "%.1f%% | %.1f MB", telemetry.processCpuPercent, telemetry.processRamMB);
            row("Stüdyo Ses Modu (DSP)",
                cfg.studioVoiceEnabled ? "Aktif (Gürültü: %.1f dB)" : "Devre Dışı",
                telemetry.studioDenoiseGainDb);
            row("Mikrofon Kazancı / Kapı",
                "+%.1f dB | %s",
                cfg.micGainBoostDb,
                cfg.micNoiseGateEnabled ? (telemetry.micGateOpen ? "Kapı Açık" : "Kapı Kapalı") : "Kapı Kapalı (Serbest)");
            row("Sanal Kamera",
                telemetry.virtualCamActive ? "Aktif (1280x720 @ 30 FPS)" : "Kapalı");
            row("Kayıt Hızı / Kırpma",
                "%dx | -%.1f sn | %u işaret",
                telemetry.recordingSpeedMultiplier,
                telemetry.totalTrimmedSec,
                telemetry.bookmarkCount);

            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(3);
    (void)fonts;
}

void ObsMainWindow::RenderAboutModal(
    const AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const ObsTheme::Fonts& fonts) {
    using ObsTheme::Sp;
    if (m_requestOpenAbout) {
        ImGui::OpenPopup("OBS-Lite Hakkında##AboutModal");
        m_aboutOpen = true;
        m_requestOpenAbout = false;
    }

    if (!m_aboutOpen) {
        return;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float maxW = vp ? std::max(Sp(420.0f), vp->Size.x * 0.90f) : Sp(540.0f);
    const float maxH = vp ? std::max(Sp(280.0f), vp->Size.y * 0.90f) : Sp(350.0f);
    if (vp) {
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSize(ImVec2(std::min(Sp(540.0f), maxW), std::min(Sp(350.0f), maxH)), ImGuiCond_Appearing);

    bool open = true;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ObsTheme::BgBase);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Sp(18.0f), Sp(16.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Sp(8.0f), Sp(8.0f)));
    if (ImGui::BeginPopupModal("OBS-Lite Hakkında##AboutModal", &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse)) {
        if (fonts.bold) ImGui::PushFont(fonts.bold);
        ImGui::TextUnformatted("OBS-Lite v2.3");
        if (fonts.bold) ImGui::PopFont();

        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::TextUnformatted("Hafif DX11 + Donanım Hızlandırmalı (NVENC / AMF / QSV) 4K, Stüdyo Ses ve Sanal Kamera");
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::Text("Kodlayıcı: %s", telemetry.activeEncoderName.c_str());
        ImGui::Text("Yakalama Altyapısı: %s", telemetry.activeCaptureName.c_str());
        ImGui::Text("Çıkış Ayarı: %ux%u @ %u fps (%u kbps)", cfg.outputWidth, cfg.outputHeight, cfg.fps, cfg.videoBitrateKbps);
        ImGui::Text("Ses Motoru: WASAPI 48 kHz Stereo (%u kbps AAC, +%.1f dB Kazanç)", cfg.audioBitrateKbps, cfg.micGainBoostDb);
        ImGui::Text("Stüdyo Ses DSP: %s", cfg.studioVoiceEnabled ? "Etkin (STFT Gürültü Engelleme + EQ + Kompresör)" : "Devre Dışı");
        ImGui::Text("Tema Modu: %s", (cfg.theme == AppTheme::Light) ? "Açık Tema (Mat Beyaz)" : "Koyu Tema (OBS Yami)");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextMuted);
        ImGui::TextUnformatted("Varsayılan Kısayollar: F9 Kayıt | F10 Duraklat | F8 Mikrofon | Makrolar (Ayarlar -> Kısayollar)");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        const float btnW = Sp(104.0f);
        const float btnH = std::max(Sp(28.0f), ImGui::GetFrameHeight() + Sp(2.0f));
        const float availX = ImGui::GetContentRegionAvail().x;
        if (availX > btnW) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + availX - btnW);
        }
        ImGui::PushStyleColor(ImGuiCol_Button, ObsTheme::Primary);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ObsTheme::PrimaryLight);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::PrimaryDark);
        ImGui::PushStyleColor(ImGuiCol_Text, ObsTheme::TextOnPrimary);
        if (ImGui::Button("Kapat", ImVec2(btnW, btnH)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            m_aboutOpen = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(4);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    if (!open) {
        m_aboutOpen = false;
    }
}

void ObsMainWindow::Render(
    AppConfig& cfg,
    const TelemetrySnapshot& telemetry,
    const UiDevicesState& devices,
    const VirtualDevicesUiState& virtualDev,
    const MeterSnapshot& desktopMeter,
    const MeterSnapshot& micMeter,
    void* previewSrv,
    uint32_t previewW,
    uint32_t previewH,
    const ObsTheme::Fonts& fonts,
    const MainWindowCallbacks& cb) {
    using ObsTheme::Sp;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (!viewport) {
        return;
    }

    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);

    const ImGuiWindowFlags hostFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_MenuBar |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ObsTheme::BgWindow);

    if (ImGui::Begin("##ObsLiteMainHost", nullptr, hostFlags)) {
        RenderMenuBar(cfg, telemetry, virtualDev, cb);

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float statusBarH = std::max(Sp(26.0f), ImGui::GetTextLineHeight() + Sp(10.0f));
        const float splitterH = Sp(5.0f);
        const float minPreviewH = Sp(60.0f);
        const float usableH = std::max(Sp(200.0f), avail.y - statusBarH - splitterH);
        const float maxDockH = std::max(Sp(160.0f), usableH - minPreviewH);
        const float controlsNeedH = DockHeaderH() + DockOuterPad() * 2.0f + Sp(16.0f) + ImGui::GetFrameHeight() * 5.0f + Sp(6.0f) * 4.0f + Sp(6.0f);
        const float minDockH = std::min(maxDockH, std::max(Sp(262.0f), controlsNeedH));
        const float maxAllowedDockH = std::min(maxDockH, std::max(minDockH, Sp(380.0f)));
        const float ratio = std::clamp(cfg.dockHeightRatio, 0.22f, 0.56f);
        const float dockRowH = std::clamp(std::floor(usableH * ratio), minDockH, maxAllowedDockH);
        const float previewAreaH = std::max(minPreviewH, usableH - dockRowH);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
        RenderPreviewCanvas(cfg, telemetry, previewSrv, previewW, previewH, fonts, cb, previewAreaH);

        // Draggable OBS horizontal splitter between preview canvas and bottom 4-dock row
        ImGui::InvisibleButton("##DockSplitter", ImVec2(avail.x, splitterH));
        const bool splitterHover = ImGui::IsItemHovered();
        const bool splitterActive = ImGui::IsItemActive();
        if (splitterHover || splitterActive) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        if (splitterActive) {
            const float dy = ImGui::GetIO().MouseDelta.y;
            if (std::fabs(dy) > 0.01f && usableH > 1.0f) {
                const float newDockH = std::clamp(dockRowH - dy, minDockH, maxAllowedDockH);
                cfg.dockHeightRatio = std::clamp(newDockH / usableH, 0.22f, 0.56f);
            }
        }
        if (ImGui::IsItemDeactivatedAfterEdit() && cb.onLayoutChanged) {
            cb.onLayoutChanged();
        }
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 sMin = ImGui::GetItemRectMin();
            const ImVec2 sMax = ImGui::GetItemRectMax();
            const ImU32 lineCol = (splitterActive || splitterHover) ? ObsTheme::PrimaryLightU32 : ObsTheme::BgWindowU32;
            dl->AddRectFilled(sMin, sMax, lineCol);
            const float gripW = Sp(48.0f);
            const float midX = (sMin.x + sMax.x) * 0.5f;
            const float midY = (sMin.y + sMax.y) * 0.5f;
            dl->AddLine(
                ImVec2(midX - gripW * 0.5f, midY),
                ImVec2(midX + gripW * 0.5f, midY),
                (splitterActive || splitterHover) ? ObsTheme::TextU32 : ObsTheme::BorderU32,
                1.0f);
        }

        RenderDockRow(cfg, telemetry, devices, virtualDev, desktopMeter, micMeter, fonts, cb, dockRowH);
        RenderStatusBar(cfg, telemetry, fonts, statusBarH);
        ImGui::PopStyleVar();

        const SettingsModalActions modalActions =
            m_settingsModal.Render(devices, virtualDev, telemetry, micMeter, fonts, cfg);
        if (modalActions.stopMicMonitor) {
            if (cb.onSetMicMonitor) {
                std::string monErr;
                (void)cb.onSetMicMonitor(false, monErr);
            }
            m_settingsModal.SetMonitorError({});
        }
        if (modalActions.previewAudioDraft && cb.onPreviewAudioSettings) {
            cb.onPreviewAudioSettings(m_settingsModal.GetDraftConfig());
        }
        if (modalActions.toggleMicMonitor && cb.onSetMicMonitor) {
            const bool wantEnable = !telemetry.micMonitorActive;
            std::string monErr;
            if (cb.onSetMicMonitor(wantEnable, monErr)) {
                m_settingsModal.SetMonitorError({});
            } else {
                m_settingsModal.SetMonitorError(monErr);
            }
        }
        if (modalActions.revertAudioPreview && cb.onRevertAudioPreview) {
            cb.onRevertAudioPreview();
        }
        if (modalActions.applied) {
            if (cb.onApplySettings) {
                cb.onApplySettings(m_settingsModal.GetDraftConfig());
            } else {
                cfg = m_settingsModal.GetDraftConfig();
            }
        }
        if (modalActions.browseOutputDir && cb.onBrowseOutputFolder) {
            cb.onBrowseOutputFolder();
        }
        if (modalActions.refreshDevices && cb.onRefreshDevices) {
            cb.onRefreshDevices();
        }
        if (modalActions.toggleVirtualCam && cb.onToggleVirtualCam) {
            cb.onToggleVirtualCam();
        }
        if (modalActions.registerVirtualCamAdmin && cb.onRegisterVirtualCam) {
            cb.onRegisterVirtualCam(true);
        }
        if (modalActions.registerVirtualCamUser && cb.onRegisterVirtualCam) {
            cb.onRegisterVirtualCam(false);
        }
        if (modalActions.unregisterVirtualCam && cb.onUnregisterVirtualCam) {
            cb.onUnregisterVirtualCam();
        }

        const WelcomeModalActions welcomeActions = m_welcomeModal.Render(cfg, fonts);
        if (welcomeActions.themeChanged && cb.onThemeChanged) {
            cb.onThemeChanged();
        }
        if (welcomeActions.completed && cb.onOnboardingCompleted) {
            cb.onOnboardingCompleted();
        }

        RenderStatsWindow(cfg, telemetry, fonts);
        RenderAboutModal(cfg, telemetry, fonts);
    }
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

} // namespace obslite
