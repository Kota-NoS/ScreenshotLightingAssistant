#include "ToolWindowScale.h"

#include <Windows.h>
#include <atomic>
#include <fstream>
#include <string>

namespace ScreenshotLightingAssistant
{
    namespace
    {
        bool ReadScale(const std::filesystem::path& path, int& percent, int minimum)
        {
            std::error_code error;
            if (std::filesystem::file_size(path, error) > 32 || error) { return false; }
            std::ifstream stream(path);
            int parsed{};
            if (!(stream >> parsed) || !ValidToolWindowScale(parsed, minimum)) { return false; }
            stream >> std::ws;
            if (!stream.eof() || stream.bad()) { return false; }
            percent = parsed;
            return true;
        }
    }

    bool LoadToolWindowScale(const std::filesystem::path& path, int& percent, int minimum)
    {
        std::error_code error;
        if (!std::filesystem::exists(path, error) && !error) {
            percent = 100;
            return true;
        }
        return !error && ReadScale(path, percent, minimum);
    }

    bool SaveToolWindowScale(const std::filesystem::path& path, int percent, int minimum)
    {
        if (path.empty() || !ValidToolWindowScale(percent, minimum)) { return false; }
        std::error_code error;
        const bool exists = std::filesystem::exists(path, error);
        int previous{};
        if (error || (exists && !ReadScale(path, previous, minimum))) { return false; }
        if (!path.parent_path().empty()) {
            std::filesystem::create_directories(path.parent_path(), error);
            if (error) { return false; }
        }

        static std::atomic<unsigned long> counter{};
        auto temporary = path;
        temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
            std::to_wstring(++counter) + L".tmp";
        const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) { return false; }
        const auto bytes = std::to_string(percent) + "\n";
        DWORD written{};
        const bool complete = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
            written == bytes.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (!complete || !MoveFileExW(temporary.c_str(), path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(temporary, error);
            return false;
        }
        return true;
    }
}
