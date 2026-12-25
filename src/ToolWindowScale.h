#pragma once

#include <array>
#include <filesystem>

namespace ScreenshotLightingAssistant
{
    inline constexpr std::array kToolWindowScaleChoices{100, 90, 80, 70};
    inline constexpr std::array kPresetWindowScaleChoices{100, 90, 80, 70, 60};

    constexpr bool ValidToolWindowScale(int percent, int minimum = kToolWindowScaleChoices.back())
    {
        return percent >= minimum && percent <= 100 && percent % 10 == 0;
    }

    constexpr float ToolWindowScale(int percent, int minimum = kToolWindowScaleChoices.back())
    {
        return ValidToolWindowScale(percent, minimum) ? static_cast<float>(percent) / 100.0F : 1.0F;
    }

    bool LoadToolWindowScale(const std::filesystem::path& path, int& percent, int minimum = kToolWindowScaleChoices.back());
    bool SaveToolWindowScale(const std::filesystem::path& path, int percent, int minimum = kToolWindowScaleChoices.back());
}
