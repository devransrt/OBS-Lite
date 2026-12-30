#include "ui/vu_meter.h"
#include "ui/obs_icons.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace obslite {

namespace {

constexpr float kMinDb = -60.0f;
constexpr float kMaxDb = 0.0f;
constexpr float kYellowDb = -20.0f;
constexpr float kRedDb = -9.0f;

inline float DbToNorm(float db) {
    if (!std::isfinite(db)) {
        return 0.0f;
    }
    return std::clamp((db - kMinDb) / (kMaxDb - kMinDb), 0.0f, 1.0f);
}

void DrawStereoTrackBar(
    ImDrawList* dl,
    const ImVec2& pMin,
    const ImVec2& pMax,
    float rmsDb,
    float peakDb,
    bool muted) {
    const float w = pMax.x - pMin.x;
    if (w <= 1.0f) {
        return;
    }

    const float yellowFrac = DbToNorm(kYellowDb); // 40 / 60
    const float redFrac    = DbToNorm(kRedDb);    // 51 / 60

    const float xGreenEnd  = pMin.x + w * yellowFrac;
    const float xYellowEnd = pMin.x + w * redFrac;

    // 1. Unlit track segments (Yami exact palette)
    dl->AddRectFilled(pMin, ImVec2(xGreenEnd, pMax.y), ObsTheme::GreenUnlitU32);
    dl->AddRectFilled(ImVec2(xGreenEnd, pMin.y), ImVec2(xYellowEnd, pMax.y), ObsTheme::YellowUnlitU32);
    dl->AddRectFilled(ImVec2(xYellowEnd, pMin.y), pMax, ObsTheme::RedUnlitU32);

    if (!muted) {
        // 2. Lit RMS bar segments
        const float rmsNorm = DbToNorm(rmsDb);
        if (rmsNorm > 0.001f) {
            const float litGreenEnd = pMin.x + w * std::min(rmsNorm, yellowFrac);
            if (litGreenEnd > pMin.x) {
                dl->AddRectFilled(pMin, ImVec2(litGreenEnd, pMax.y), ObsTheme::GreenLitU32);
            }
            if (rmsNorm > yellowFrac) {
                const float litYellowEnd = pMin.x + w * std::min(rmsNorm, redFrac);
                if (litYellowEnd > xGreenEnd) {
                    dl->AddRectFilled(ImVec2(xGreenEnd, pMin.y), ImVec2(litYellowEnd, pMax.y), ObsTheme::YellowLitU32);
                }
            }
            if (rmsNorm > redFrac) {
                const float litRedEnd = pMin.x + w * std::min(rmsNorm, 1.0f);
                if (litRedEnd > xYellowEnd) {
                    dl->AddRectFilled(ImVec2(xYellowEnd, pMin.y), ImVec2(litRedEnd, pMax.y), ObsTheme::RedLitU32);
                }
            }
        }

        // 3. 2px white/bright peak-hold marker
        if (peakDb > (kMinDb + 0.5f)) {
            const float peakNorm = DbToNorm(peakDb);
            const float markerW = 2.0f;
            const float markerX = std::clamp(pMin.x + w * peakNorm - markerW * 0.5f, pMin.x, pMax.x - markerW);
            dl->AddRectFilled(ImVec2(markerX, pMin.y), ImVec2(markerX + markerW, pMax.y), ObsTheme::TextU32);
        }
    }
}

} // namespace

MixerChannelActions DrawObsMixerChannel(
    const char* id,
    const char* label,
    bool isMic,
    float& volume,
    bool& muted,
    const MeterSnapshot& meter,
    const ObsTheme::Fonts& fonts) {
    MixerChannelActions actions;
    ImGui::PushID(id);

    using ObsTheme::Sp;
    const ImGuiStyle& style = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float availW = std::max(Sp(120.0f), ImGui::GetContentRegionAvail().x);
    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float headerH = ImGui::GetTextLineHeight();

    // 1. Top header: icon + label + right-aligned dB readout
    const float iconSize = Sp(14.0f);
    const ImVec2 iconCenter(rowStart.x + Sp(8.0f), rowStart.y + headerH * 0.5f);
    const ImU32 iconCol = muted ? ObsTheme::RedLitU32 : ObsTheme::TextLightU32;
    if (isMic) {
        ObsIcons::DrawMic(dl, iconCenter, iconSize, iconCol, muted);
    } else {
        ObsIcons::DrawSpeaker(dl, iconCenter, iconSize, iconCol, muted);
    }

    ImGui::SetCursorScreenPos(ImVec2(rowStart.x + Sp(21.0f), rowStart.y));
    ImGui::PushStyleColor(ImGuiCol_Text, muted ? ObsTheme::TextMuted : ObsTheme::TextLight);
    ImGui::TextUnformatted(label ? label : "");
    ImGui::PopStyleColor();

    const float maxPeakDb = std::clamp(std::max(meter.peakL, meter.peakR), kMinDb, kMaxDb);
    char dbBuf[32];
    if (muted || maxPeakDb <= (kMinDb + 0.5f)) {
        std::snprintf(dbBuf, sizeof(dbBuf), "-inf dB");
    } else {
        std::snprintf(dbBuf, sizeof(dbBuf), "%.1f dB", maxPeakDb);
    }

    ImFont* dbFont = fonts.small ? fonts.small : ImGui::GetFont();
    const float dbFontSize = dbFont ? dbFont->FontSize : ImGui::GetFontSize();
    const ImVec2 dbTextSize = dbFont ? dbFont->CalcTextSizeA(dbFontSize, FLT_MAX, 0.0f, dbBuf) : ImGui::CalcTextSize(dbBuf);
    const ImVec2 dbPos(
        rowStart.x + availW - dbTextSize.x,
        rowStart.y + (headerH - dbTextSize.y) * 0.5f);
    const ImU32 dbCol = muted
        ? ObsTheme::TextMutedU32
        : ((maxPeakDb > -3.0f) ? ObsTheme::RedLitU32 : ObsTheme::TextMutedU32);
    dl->AddText(dbFont, dbFontSize, dbPos, dbCol, dbBuf);

    // 2. Stereo VU meter tracks + subtle dB scale ticks
    ImGui::SetCursorScreenPos(ImVec2(rowStart.x, rowStart.y + headerH + Sp(4.0f)));
    const ImVec2 meterPos = ImGui::GetCursorScreenPos();
    const float trackH = Sp(4.0f);
    const float trackGap = Sp(2.0f);
    const float tickLen = Sp(3.0f);
    const float scaleFontSize = dbFont ? std::max(Sp(10.0f), dbFont->FontSize * 0.80f) : Sp(10.5f);
    const float scaleLabelH = scaleFontSize + Sp(2.0f);
    const float meterBlockH = trackH * 2.0f + trackGap + Sp(2.0f) + tickLen + scaleLabelH;

    // Subtle dark frame behind stereo bars
    const float barsBotY = meterPos.y + trackH * 2.0f + trackGap;
    dl->AddRectFilled(
        ImVec2(meterPos.x - 1.0f, meterPos.y - 1.0f),
        ImVec2(meterPos.x + availW + 1.0f, barsBotY + 1.0f),
        ObsTheme::BgWindowU32);

    DrawStereoTrackBar(
        dl,
        ImVec2(meterPos.x, meterPos.y),
        ImVec2(meterPos.x + availW, meterPos.y + trackH),
        meter.rmsL,
        meter.peakL,
        muted);

    DrawStereoTrackBar(
        dl,
        ImVec2(meterPos.x, meterPos.y + trackH + trackGap),
        ImVec2(meterPos.x + availW, barsBotY),
        meter.rmsR,
        meter.peakR,
        muted);

    static constexpr int kTicks[] = { -60, -50, -40, -30, -20, -15, -10, -5, 0 };
    const float tickTopY = barsBotY + Sp(2.0f);
    const float tickBotY = tickTopY + tickLen;
    const float labelY = tickBotY + 1.0f;

    for (int dbTick : kTicks) {
        const float norm = DbToNorm(static_cast<float>(dbTick));
        const float tx = std::floor(meterPos.x + availW * norm + 0.5f);
        dl->AddLine(ImVec2(tx, tickTopY), ImVec2(tx, tickBotY), ObsTheme::Grey1U32, 1.0f);

        // Skip intermediate -15/-5 labels only if dock becomes ultra-narrow
        if (availW < Sp(210.0f) && (dbTick == -15 || dbTick == -5)) {
            continue;
        }

        char tickBuf[16];
        std::snprintf(tickBuf, sizeof(tickBuf), "%d", dbTick);
        const ImVec2 ts = dbFont ? dbFont->CalcTextSizeA(scaleFontSize, FLT_MAX, 0.0f, tickBuf) : ImGui::CalcTextSize(tickBuf);
        float lx = tx - ts.x * 0.5f;
        if (dbTick == -60) {
            lx = meterPos.x;
        } else if (dbTick == 0) {
            lx = meterPos.x + availW - ts.x;
        }
        lx = std::clamp(lx, meterPos.x, meterPos.x + availW - ts.x);
        dl->AddText(dbFont, scaleFontSize, ImVec2(lx, labelY), ObsTheme::TextMutedU32, tickBuf);
    }

    ImGui::Dummy(ImVec2(availW, meterBlockH));

    // 3. Volume Slider (0.0f .. 1.5f) + Mute button + Gear button
    const float btnSize = ImGui::GetFrameHeight();
    const float spacing = style.ItemInnerSpacing.x;
    const float sliderW = std::max(Sp(60.0f), availW - btnSize * 2.0f - spacing * 2.0f);

    volume = std::clamp(volume, 0.0f, 1.5f);
    ImGui::SetNextItemWidth(sliderW);
    if (ImGui::SliderFloat("##vol", &volume, 0.0f, 1.5f, "", ImGuiSliderFlags_AlwaysClamp)) {
        actions.volumeChanged = true;
    }

    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        volume = 1.0f;
        actions.volumeChanged = true;
    }

    // Draw flat OBS Yami fill bar to the left of the slider grab
    const ImVec2 sMin = ImGui::GetItemRectMin();
    const ImVec2 sMax = ImGui::GetItemRectMax();
    const float frac = std::clamp(volume / 1.5f, 0.0f, 1.0f);
    const float grabHalf = style.GrabMinSize * 0.5f;
    const float grabCenter = sMin.x + 2.0f + grabHalf + frac * std::max(0.0f, (sMax.x - sMin.x) - 4.0f - style.GrabMinSize);
    const float fillRight = grabCenter - grabHalf - 1.0f;
    if (fillRight > sMin.x + 3.0f) {
        const float barYMid = (sMin.y + sMax.y) * 0.5f;
        dl->AddRectFilled(
            ImVec2(sMin.x + 2.0f, barYMid - Sp(2.0f)),
            ImVec2(fillRight, barYMid + Sp(2.0f)),
            muted ? ObsTheme::Grey1U32 : ObsTheme::PrimaryU32,
            1.0f);
    }

    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        const float gainLinear = volume * volume * volume;
        if (volume <= 0.001f) {
            ImGui::SetTooltip("Ses Düzeyi: %%0 (-inf dB)\nÇift tık: %%100 (0.0 dB)");
        } else {
            const float gainDb = 20.0f * std::log10(gainLinear);
            ImGui::SetTooltip("Ses Düzeyi: %.0f%% (%+.1f dB)\nÇift tık: %%100 (0.0 dB)", volume * 100.0f, gainDb);
        }
    }

    // Mute button (crimson when muted)
    ImGui::SameLine(0.0f, spacing);
    if (muted) {
        const bool isLight = (ObsTheme::GetActiveTheme() == AppTheme::Light);
        const ImVec4 bgMut = isLight ? ObsTheme::RedLit : ObsTheme::RedUnlit;
        ImGui::PushStyleColor(ImGuiCol_Button, bgMut);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0xB8 / 255.0f, 0x22 / 255.0f, 0x3C / 255.0f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ObsTheme::RedLit);
        ImGui::PushStyleColor(ImGuiCol_Border, ObsTheme::RedLit);
    }
    if (ImGui::Button("##mute", ImVec2(btnSize, btnSize))) {
        muted = !muted;
        actions.muteToggled = true;
    }
    if (muted) {
        ImGui::PopStyleColor(4);
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        const ImVec2 center((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f);
        const ImU32 mIconCol = muted ? ObsTheme::TextOnPrimaryU32 : ObsTheme::TextLightU32;
        if (isMic) {
            ObsIcons::DrawMic(dl, center, btnSize * 0.62f, mIconCol, muted);
        } else {
            ObsIcons::DrawSpeaker(dl, center, btnSize * 0.62f, mIconCol, muted);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", muted ? "Sesi Aç" : "Sesi Kapat");
        }
    }

    // Settings gear button
    ImGui::SameLine(0.0f, spacing);
    if (ImGui::Button("##gear", ImVec2(btnSize, btnSize))) {
        actions.openSettings = true;
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        const ImVec2 center((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f);
        ObsIcons::DrawGear(dl, center, btnSize * 0.58f, ObsTheme::TextLightU32);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Ses Ayarları");
        }
    }

    ImGui::PopID();
    return actions;
}

} // namespace obslite
