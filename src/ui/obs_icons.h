#pragma once

#include "imgui.h"

#include <algorithm>
#include <cmath>

namespace obslite::ObsIcons {

namespace detail {
inline constexpr float kPi = 3.14159265358979323846f;

inline float Snap(float v) {
    return std::floor(v + 0.5f);
}
} // namespace detail

inline void DrawMonitor(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);
    const float halfW = size * 0.42f;
    const float topY = center.y - size * 0.36f;
    const float botY = center.y + size * 0.18f;

    // Screen frame
    dl->AddRect(
        ImVec2(center.x - halfW, topY),
        ImVec2(center.x + halfW, botY),
        col,
        std::max(1.0f, size * 0.08f),
        0,
        t);

    // Subtle inner top-left reflection line for flat display clarity
    dl->AddRectFilled(
        ImVec2(center.x - halfW + t * 1.4f, topY + t * 1.4f),
        ImVec2(center.x + halfW - t * 1.4f, botY - t * 1.4f),
        (col & 0x00FFFFFF) | 0x22000000);

    // Stand neck
    dl->AddLine(
        ImVec2(detail::Snap(center.x), botY),
        ImVec2(detail::Snap(center.x), center.y + size * 0.34f),
        col,
        t);

    // Stand base
    dl->AddLine(
        ImVec2(center.x - size * 0.24f, center.y + size * 0.35f),
        ImVec2(center.x + size * 0.24f, center.y + size * 0.35f),
        col,
        t);
}

inline void DrawWindow(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);
    const float halfW = size * 0.41f;
    const float halfH = size * 0.34f;
    const ImVec2 pMin(center.x - halfW, center.y - halfH);
    const ImVec2 pMax(center.x + halfW, center.y + halfH);

    // Outer window frame
    dl->AddRect(pMin, pMax, col, std::max(1.0f, size * 0.08f), 0, t);

    // Top titlebar bar
    const float titleBot = pMin.y + size * 0.20f;
    dl->AddRectFilled(
        pMin,
        ImVec2(pMax.x, titleBot),
        col,
        std::max(1.0f, size * 0.08f),
        ImDrawFlags_RoundCornersTop);
}

inline void DrawGamepad(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);

    // Main horizontal controller body
    dl->AddRectFilled(
        ImVec2(center.x - size * 0.36f, center.y - size * 0.20f),
        ImVec2(center.x + size * 0.36f, center.y + size * 0.12f),
        col,
        size * 0.14f);

    // Left and right grip handles
    dl->AddCircleFilled(ImVec2(center.x - size * 0.28f, center.y + size * 0.14f), size * 0.14f, col, 12);
    dl->AddCircleFilled(ImVec2(center.x + size * 0.28f, center.y + size * 0.14f), size * 0.14f, col, 12);

    // Adaptive contrast cutout (dark cutouts over bright icon, white cutouts over dark icon)
    const uint32_t r = (col >> IM_COL32_R_SHIFT) & 0xFFu;
    const uint32_t g = (col >> IM_COL32_G_SHIFT) & 0xFFu;
    const uint32_t b = (col >> IM_COL32_B_SHIFT) & 0xFFu;
    const ImU32 cut = ((r + g + b) < 380u)
        ? IM_COL32(0xFF, 0xFF, 0xFF, 0xFF)
        : IM_COL32(0x1D, 0x1F, 0x26, 0xFF);
    const float dpadX = center.x - size * 0.18f;
    const float dpadY = center.y - size * 0.04f;
    dl->AddLine(ImVec2(dpadX - size * 0.09f, dpadY), ImVec2(dpadX + size * 0.09f, dpadY), cut, t);
    dl->AddLine(ImVec2(dpadX, dpadY - size * 0.09f), ImVec2(dpadX, dpadY + size * 0.09f), cut, t);

    dl->AddCircleFilled(ImVec2(center.x + size * 0.15f, center.y - size * 0.08f), std::max(1.1f, size * 0.055f), cut, 8);
    dl->AddCircleFilled(ImVec2(center.x + size * 0.24f, center.y + size * 0.01f), std::max(1.1f, size * 0.055f), cut, 8);
}

inline void DrawEye(ImDrawList* dl, ImVec2 center, float size, ImU32 col, bool visible = true) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);
    const float rx = size * 0.42f;
    const float ry = size * 0.34f;
    const ImVec2 left(center.x - rx, center.y);
    const ImVec2 right(center.x + rx, center.y);

    dl->PathClear();
    dl->PathLineTo(left);
    dl->PathBezierQuadraticCurveTo(ImVec2(center.x, center.y - ry), right, 10);
    dl->PathStroke(col, ImDrawFlags_None, t);

    dl->PathClear();
    dl->PathLineTo(left);
    dl->PathBezierQuadraticCurveTo(ImVec2(center.x, center.y + ry), right, 10);
    dl->PathStroke(col, ImDrawFlags_None, t);

    if (visible) {
        dl->AddCircleFilled(center, std::max(1.6f, size * 0.14f), col, 14);
    } else {
        dl->AddCircle(center, std::max(1.5f, size * 0.12f), col, 12, t * 0.85f);
        dl->AddLine(
            ImVec2(center.x - size * 0.36f, center.y + size * 0.32f),
            ImVec2(center.x + size * 0.36f, center.y - size * 0.32f),
            col,
            std::max(1.5f, size * 0.11f));
    }
}

inline void DrawLock(ImDrawList* dl, ImVec2 center, float size, ImU32 col, bool locked = true) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);
    const float bodyHalfW = size * 0.30f;
    const float bodyTop = center.y - size * 0.04f;
    const float bodyBot = center.y + size * 0.38f;

    // Shackle arch
    const float shackleR = size * 0.19f;
    const float shackleX = locked ? center.x : (center.x + size * 0.22f);
    const float shackleY = bodyTop;
    dl->PathClear();
    dl->PathArcTo(ImVec2(shackleX, shackleY), shackleR, -detail::kPi, 0.0f, 12);
    dl->PathStroke(col, ImDrawFlags_None, t);

    // Padlock body
    dl->AddRectFilled(
        ImVec2(center.x - bodyHalfW, bodyTop),
        ImVec2(center.x + bodyHalfW, bodyBot),
        col,
        std::max(1.0f, size * 0.08f));
}

inline void DrawPlus(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.6f, size * 0.13f);
    const float arm = size * 0.34f;
    const float cx = detail::Snap(center.x);
    const float cy = detail::Snap(center.y);
    dl->AddLine(ImVec2(cx - arm, cy), ImVec2(cx + arm, cy), col, t);
    dl->AddLine(ImVec2(cx, cy - arm), ImVec2(cx, cy + arm), col, t);
}

inline void DrawMinus(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.6f, size * 0.13f);
    const float arm = size * 0.34f;
    const float cy = detail::Snap(center.y);
    dl->AddLine(ImVec2(center.x - arm, cy), ImVec2(center.x + arm, cy), col, t);
}

inline void DrawGear(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float ringR = size * 0.26f;
    const float outerR = size * 0.42f;
    const float innerR = size * 0.29f;
    const float ringThickness = std::max(1.4f, size * 0.13f);
    const float toothThickness = std::max(1.5f, size * 0.14f);

    dl->AddCircle(center, ringR, col, 16, ringThickness);
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * (detail::kPi * 0.25f);
        const float ca = std::cos(a);
        const float sa = std::sin(a);
        dl->AddLine(
            ImVec2(center.x + ca * innerR, center.y + sa * innerR),
            ImVec2(center.x + ca * outerR, center.y + sa * outerR),
            col,
            toothThickness);
    }
}

inline void DrawSpeaker(ImDrawList* dl, ImVec2 center, float size, ImU32 col, bool muted = false) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);

    // Speaker left box
    dl->AddRectFilled(
        ImVec2(center.x - size * 0.38f, center.y - size * 0.14f),
        ImVec2(center.x - size * 0.16f, center.y + size * 0.14f),
        col,
        1.0f);

    // Speaker flare (clockwise winding in Y-down coordinates)
    dl->AddQuadFilled(
        ImVec2(center.x - size * 0.18f, center.y - size * 0.14f),
        ImVec2(center.x + size * 0.04f, center.y - size * 0.34f),
        ImVec2(center.x + size * 0.04f, center.y + size * 0.34f),
        ImVec2(center.x - size * 0.18f, center.y + size * 0.14f),
        col);

    if (!muted) {
        dl->PathClear();
        dl->PathArcTo(ImVec2(center.x + size * 0.06f, center.y), size * 0.17f, -0.36f * detail::kPi, 0.36f * detail::kPi, 8);
        dl->PathStroke(col, ImDrawFlags_None, t);

        dl->PathClear();
        dl->PathArcTo(ImVec2(center.x + size * 0.06f, center.y), size * 0.31f, -0.36f * detail::kPi, 0.36f * detail::kPi, 10);
        dl->PathStroke(col, ImDrawFlags_None, t);
    } else {
        const float x0 = center.x + size * 0.14f;
        const float x1 = center.x + size * 0.38f;
        const float y0 = center.y - size * 0.13f;
        const float y1 = center.y + size * 0.13f;
        dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), col, t);
        dl->AddLine(ImVec2(x0, y1), ImVec2(x1, y0), col, t);
    }
}

inline void DrawMic(ImDrawList* dl, ImVec2 center, float size, ImU32 col, bool muted = false) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);

    // Mic capsule
    const float capW = size * 0.15f;
    dl->AddRectFilled(
        ImVec2(center.x - capW, center.y - size * 0.38f),
        ImVec2(center.x + capW, center.y + size * 0.04f),
        col,
        capW);

    // U-shaped cradle
    dl->PathClear();
    dl->PathArcTo(ImVec2(center.x, center.y - size * 0.02f), size * 0.27f, 0.05f * detail::kPi, 0.95f * detail::kPi, 12);
    dl->PathStroke(col, ImDrawFlags_None, t);

    // Stem and base
    const float cx = detail::Snap(center.x);
    dl->AddLine(ImVec2(cx, center.y + size * 0.25f), ImVec2(cx, center.y + size * 0.39f), col, t);
    dl->AddLine(ImVec2(center.x - size * 0.18f, center.y + size * 0.39f), ImVec2(center.x + size * 0.18f, center.y + size * 0.39f), col, t);

    if (muted) {
        dl->AddLine(
            ImVec2(center.x - size * 0.34f, center.y + size * 0.32f),
            ImVec2(center.x + size * 0.34f, center.y - size * 0.32f),
            col,
            std::max(1.5f, size * 0.11f));
    }
}

inline void DrawRecordDot(ImDrawList* dl, ImVec2 center, float size, ImU32 col, bool filled = true) {
    if (!dl || size <= 0.0f) return;
    const float r = size * 0.35f;
    if (filled) {
        dl->AddCircleFilled(center, r, col, 20);
    } else {
        dl->AddCircle(center, r, col, 20, std::max(1.4f, size * 0.11f));
    }
}

inline void DrawPause(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float barW = std::max(2.0f, size * 0.20f);
    const float halfH = size * 0.32f;
    const float gap = size * 0.12f;
    const float rounding = std::max(0.5f, barW * 0.20f);

    dl->AddRectFilled(
        ImVec2(center.x - gap - barW, center.y - halfH),
        ImVec2(center.x - gap, center.y + halfH),
        col,
        rounding);
    dl->AddRectFilled(
        ImVec2(center.x + gap, center.y - halfH),
        ImVec2(center.x + gap + barW, center.y + halfH),
        col,
        rounding);
}

inline void DrawFolder(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float halfW = size * 0.41f;
    const float topY = center.y - size * 0.30f;
    const float midY = center.y - size * 0.17f;
    const float botY = center.y + size * 0.31f;

    // Folder tab (clockwise)
    dl->AddQuadFilled(
        ImVec2(center.x - halfW, topY),
        ImVec2(center.x - size * 0.08f, topY),
        ImVec2(center.x + size * 0.02f, midY),
        ImVec2(center.x - halfW, midY),
        col);

    // Folder body
    dl->AddRectFilled(
        ImVec2(center.x - halfW, midY),
        ImVec2(center.x + halfW, botY),
        col,
        std::max(1.0f, size * 0.08f),
        ImDrawFlags_RoundCornersBottom | ImDrawFlags_RoundCornersTopRight);
}

inline void DrawExit(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.11f);
    const float half = size * 0.35f;

    // Door frame on left (C-shape)
    dl->AddLine(ImVec2(center.x - half, center.y - half), ImVec2(center.x + half * 0.10f, center.y - half), col, t);
    dl->AddLine(ImVec2(center.x - half, center.y - half), ImVec2(center.x - half, center.y + half), col, t);
    dl->AddLine(ImVec2(center.x - half, center.y + half), ImVec2(center.x + half * 0.10f, center.y + half), col, t);

    // Arrow leaving to the right
    const float ax0 = center.x - half * 0.22f;
    const float ax1 = center.x + half;
    const float head = size * 0.17f;
    dl->AddLine(ImVec2(ax0, center.y), ImVec2(ax1, center.y), col, t);
    dl->AddLine(ImVec2(ax1 - head, center.y - head), ImVec2(ax1, center.y), col, t);
    dl->AddLine(ImVec2(ax1 - head, center.y + head), ImVec2(ax1, center.y), col, t);
}

inline void DrawCamera(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float bodyL = center.x - size * 0.42f;
    const float bodyR = center.x + size * 0.14f;
    const float bodyT = center.y - size * 0.27f;
    const float bodyB = center.y + size * 0.27f;
    dl->AddRectFilled(
        ImVec2(bodyL, bodyT),
        ImVec2(bodyR, bodyB),
        col,
        std::max(1.0f, size * 0.10f));

    // Trapezoid lens cone on right
    dl->AddQuadFilled(
        ImVec2(bodyR + size * 0.04f, center.y - size * 0.14f),
        ImVec2(center.x + size * 0.42f, center.y - size * 0.28f),
        ImVec2(center.x + size * 0.42f, center.y + size * 0.28f),
        ImVec2(bodyR + size * 0.04f, center.y + size * 0.14f),
        col);
}

inline void DrawImage(ImDrawList* dl, ImVec2 center, float size, ImU32 col) {
    if (!dl || size <= 0.0f) return;
    const float t = std::max(1.3f, size * 0.10f);
    const float halfW = size * 0.42f;
    const float halfH = size * 0.34f;
    const ImVec2 pMin(center.x - halfW, center.y - halfH);
    const ImVec2 pMax(center.x + halfW, center.y + halfH);
    dl->AddRect(pMin, pMax, col, std::max(1.0f, size * 0.08f), 0, t);
    // Sun circle top-left
    dl->AddCircleFilled(ImVec2(pMin.x + size * 0.24f, pMin.y + size * 0.22f), std::max(1.4f, size * 0.09f), col, 10);
    // Mountain ridge bottom
    dl->AddTriangleFilled(
        ImVec2(pMin.x + t, pMax.y - t),
        ImVec2(center.x + size * 0.10f, center.y - size * 0.02f),
        ImVec2(pMax.x - t, pMax.y - t),
        col);
}

} // namespace obslite::ObsIcons
