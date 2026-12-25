#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace ScreenshotLightingAssistant::UI
{
    template <class LightRange>
    int VisiblePresetDetailRowCount(const LightRange& a_lights, bool a_screenPlacementEnabled)
    {
        return static_cast<int>(std::count_if(a_lights.begin(), a_lights.end(), [](const auto& light) {
            return light.placed && light.enabled;
        })) + (a_screenPlacementEnabled ? 1 : 0);
    }

    // Geometry only: test responsive cards without a game or an ImGui context.
    struct PresetCardLayout
    {
        float height;
        float diagramX;
        float diagramY;
        float diagramSize;
        float labelsX;
        float labelsY;
        float labelsWidth;
        float rowHeight;
        float rowGap;
        bool horizontal;
        float titleX;
        float titleY;
        float titleWidth;
        float titleHeight;
    };

    inline float MinimumPresetCardWidth(float a_labelTextWidth, float scale = 1.0F)
    {
        return a_labelTextWidth + 182.0F * scale;
    }

    inline PresetCardLayout CalculatePresetCardLayout(float a_width, float a_fontHeight, float a_labelTextWidth, int a_count,
        float scale = 1.0F)
    {
        const float padding = 8.0F * scale;
        const float gap = 6.0F * scale;
        constexpr float cameraHeight = 15.0F;
        const float inner = std::max(1.0F, a_width - padding * 2.0F);
        const float titleHeight = a_fontHeight * 2.0F;
        const float labelWidth = a_labelTextWidth + 16.0F * scale;
        const float rowHeight = a_fontHeight + 4.0F * scale;
        const float rowGap = 3.0F * scale;
        // Three regular-light rows keep ordinary cards aligned. A saved screen
        // placement light adds one explicit fourth row rather than overlapping
        // the title or diagram.
        const int rows = std::clamp(a_count, 3, 4);
        const float rowsHeight = rowHeight * rows + rowGap * (rows - 1);
        const bool horizontal = a_width >= MinimumPresetCardWidth(a_labelTextWidth, scale);
        const float minimumDiagram = 144.0F * scale;
        const float maximumDiagram = 168.0F * scale;
        const float diagram = horizontal ? std::clamp(inner - gap - labelWidth, minimumDiagram, maximumDiagram) :
            std::min(inner, maximumDiagram);
        const float diagramHeight = diagram + cameraHeight * (diagram / 140.0F);
        if (horizontal) {
            const float bodyHeight = std::max(diagramHeight, titleHeight + gap + rowsHeight);
            const float infoX = padding + diagram + gap;
            const float infoWidth = inner - diagram - gap;
            return { padding * 2.0F + bodyHeight, padding, padding + (bodyHeight - diagramHeight) * 0.5F, diagram,
                infoX, padding + titleHeight + gap, infoWidth, rowHeight, rowGap, true,
                infoX, padding, infoWidth, titleHeight };
        }
        // Only very narrow cards stack; names and legends retain their font size.
        return { padding * 2.0F + titleHeight + gap + diagramHeight + gap + rowsHeight,
            padding + (inner - diagram) * 0.5F, padding + titleHeight + gap, diagram,
            padding, padding + titleHeight + gap + diagramHeight + gap, inner, rowHeight, rowGap, false,
            padding, padding, inner, titleHeight };
    }

    // Registration names are validated UTF-8. Never split a codepoint or shrink
    // the font to fit a long name. The card tooltip still contains the full name.
    template <class Measure>
    std::array<std::string, 2> PresetTitleLines(std::string_view name, float width, Measure measure)
    {
        std::array<std::string, 2> lines;
        std::size_t offset = 0;
        for (auto& line : lines) {
            while (offset < name.size()) {
                auto next = offset + 1;
                while (next < name.size() && (static_cast<unsigned char>(name[next]) & 0xC0U) == 0x80U) { ++next; }
                const auto candidate = line + std::string(name.substr(offset, next - offset));
                if (measure(candidate) > width) { break; }
                line = candidate;
                offset = next;
            }
        }
        if (offset < name.size()) {
            auto& last = lines.back();
            while (!last.empty() && measure(last + "...") > width) {
                auto start = last.size() - 1;
                while (start > 0 && (static_cast<unsigned char>(last[start]) & 0xC0U) == 0x80U) { --start; }
                last.resize(start);
            }
            if (measure(last + "...") <= width) { last += "..."; }
        }
        return lines;
    }
}
