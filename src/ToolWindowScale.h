#pragma once

#include <array>
#include <filesystem>

namespace ScreenshotLightingAssistant
{
    inline constexpr std::array kToolWindowScaleChoices{100, 90, 80, 70};

    constexpr bool ValidToolWindowScale(int percent)
    {
        for (const int choice : kToolWindowScaleChoices) {
            if (choice == percent) { return true; }
        }
        return false;
    }

    constexpr float ToolWindowScale(int percent)
    {
        return ValidToolWindowScale(percent) ? static_cast<float>(percent) / 100.0F : 1.0F;
    }

    bool LoadToolWindowScale(const std::filesystem::path& path, int& percent);
    bool SaveToolWindowScale(const std::filesystem::path& path, int percent);
}
