#pragma once

#include <cstdint>
#include <string_view>

// Stored in the existing homeSpace setting.
enum class ReadingMode : uint8_t { Local = 0, WeRead = 1, Fanqie = 2 };

inline constexpr const char* ReadingModeNames[] = {"本地阅读", "微信读书", "番茄小说"};

constexpr ReadingMode modeForBookPath(std::string_view path) {
    if (path.substr(0, 8) == "/WeRead/") return ReadingMode::WeRead;
    if (path.substr(0, 8) == "/Fanqie/") return ReadingMode::Fanqie;
    return ReadingMode::Local;
}

constexpr const char* modeRecentKey(ReadingMode mode) {
    switch (mode) {
        case ReadingMode::WeRead: return "wrRecent";
        case ReadingMode::Fanqie: return "fqRecent";
        default: return "recent";
    }
}
